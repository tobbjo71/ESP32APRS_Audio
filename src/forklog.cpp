/*
 SM0TGY 2.38: diagnostic log.

 Every 10 min, 60 s after start-up and at once after a crash restart (2.42) the tracker writes one JSON line with the /diag values
 (src/webservice.cpp forkDiagJson) to /diaglog.jsonl in its own flash (LittleFS). When the file
 passes 128 kB it becomes /diaglog.old, so about two weeks are kept. /diaglog downloads both.

 Optionally the lines not yet sent are uploaded as a new file to a private GitHub repository
 (logs/YYYY-MM-DD/HHMMSS.jsonl) with a fine-grained token that only may write that repository.
 The token is entered on the Hardware page and kept in the tracker's settings, never in the
 firmware (the firmware files are public). Upload every N minutes and 2 minutes after a crash
 restart, when the Wi-Fi client is connected. Lines that could not be sent are kept (up to
 48 kB in PSRAM) and sent next time.
*/
#include <Arduino.h>
#include <WiFi.h>
#include <LITTLEFS.h>
#include "esp_heap_caps.h"
#include "webservice.h"

extern fs::LITTLEFSFS LITTLEFS;
extern size_t forkDiagJson(char *b, size_t cap, const char *evt);
extern int diagResetReason;
#ifdef FORK_OTA_GITHUB
extern int forkGithubPutFile(const char *repo, const char *token, const char *path, const uint8_t *data, size_t len, char *err, size_t errCap);
#endif

#define FLOG_FILE "/diaglog.jsonl"
#define FLOG_OLD "/diaglog.old"
#define FLOG_MAXFILE (128 * 1024)
#define FLOG_PENDCAP (48 * 1024)
#define FLOG_SNAP_MS (10UL * 60UL * 1000UL)

static char *pend = NULL; // lines not yet uploaded (PSRAM)
static char *line = NULL; // one JSON line (PSRAM)
#define FLOG_LINECAP 2048
static size_t pendLen = 0;
static SemaphoreHandle_t pendMx = NULL;
static SemaphoreHandle_t lineMx = NULL; // flogAppend runs from the log task and from the web handler
static volatile bool upRunning = false;
static char upResult[160] = "not yet";
static time_t upLastOk = 0;
static uint32_t upCount = 0;

const char *forkLogStatus() { return upResult; }
time_t forkLogLastOk() { return upLastOk; }
size_t forkLogPending() { return pendLen; }

// Writes line[0..n) to the flash file and the upload buffer. Caller holds lineMx.
static void flogWriteLine(size_t n);

static void flogAppend(const char *evt)
{
	if (!line || !lineMx || !xSemaphoreTake(lineMx, 2000 / portTICK_PERIOD_MS))
		return;
	size_t n = forkDiagJson(line, FLOG_LINECAP, evt);
	if (n == 0)
	{
		xSemaphoreGive(lineMx);
		return;
	}
	flogWriteLine(n);
	xSemaphoreGive(lineMx);
}

/*
 SM0TGY 2.51: one log line per packet sent on RF ("tx") and per packet heard on RF ("rx"),
 so that a missing echo can be told from a missing beacon (2026-12-24/25: the rx counter went
 from 2 to 1 per 10 min while Direwolf heard every beacon). The radio task only copies the TNC2
 header (source>dest,path) into a small PSRAM ring; the log task writes the lines, so the radio
 task never waits for flash. A full ring drops the event and counts it ("lost" in the next line).
*/
#define FEV_N 32
#define FEV_HDR 96
struct FEv
{
	time_t t;
	uint32_t up;
	int16_t mv;
	char tx;
	char hdr[FEV_HDR];
};
static FEv *fev = NULL;
static volatile uint8_t fevHead = 0, fevTail = 0; // head: next to write, tail: next to read
static volatile uint32_t fevLost = 0;
static portMUX_TYPE fevMux = portMUX_INITIALIZER_UNLOCKED;

void forkLogPacket(bool tx, const char *tnc2, size_t len, int mV)
{
	if (!fev || !tnc2)
		return;
	time_t t = time(NULL);
	uint32_t up = millis() / 1000;
	portENTER_CRITICAL(&fevMux);
	uint8_t h = fevHead, nx = (uint8_t)((h + 1) % FEV_N);
	if (nx == fevTail)
	{
		fevLost++;
		portEXIT_CRITICAL(&fevMux);
		return;
	}
	FEv *e = &fev[h];
	e->t = t;
	e->up = up;
	e->mv = (int16_t)(mV < -32768 ? -32768 : (mV > 32767 ? 32767 : mV));
	e->tx = tx ? 1 : 0;
	size_t k = 0;
	for (; k < len && k < FEV_HDR - 1 && tnc2[k] && tnc2[k] != ':'; k++)
	{
		char c = tnc2[k];
		e->hdr[k] = (c >= 0x21 && c <= 0x7e && c != '"' && c != '\\') ? c : '?';
	}
	e->hdr[k] = 0;
	fevHead = nx;
	portEXIT_CRITICAL(&fevMux);
}

static void flogDrainPackets()
{
	if (!fev || !line || !lineMx)
		return;
	while (fevTail != fevHead)
	{
		FEv e;
		portENTER_CRITICAL(&fevMux);
		e = fev[fevTail];
		fevTail = (uint8_t)((fevTail + 1) % FEV_N);
		uint32_t lost = fevLost;
		fevLost = 0;
		portEXIT_CRITICAL(&fevMux);
		if (!xSemaphoreTake(lineMx, 2000 / portTICK_PERIOD_MS))
			return;
		struct tm u;
		gmtime_r(&e.t, &u);
		int n = snprintf(line, FLOG_LINECAP, "{\"t\":\"%04d-%02d-%02dT%02d:%02d:%02dZ\",\"evt\":\"%s\",\"ver\":\"" FORK_VERSION "\",\"up\":%lu,\"pkt\":\"%s\"",
						 u.tm_year + 1900, u.tm_mon + 1, u.tm_mday, u.tm_hour, u.tm_min, u.tm_sec, e.tx ? "tx" : "rx", (unsigned long)e.up, e.hdr);
		if (!e.tx && n > 0 && n < FLOG_LINECAP)
			n += snprintf(line + n, FLOG_LINECAP - n, ",\"mv\":%d", (int)e.mv);
		if (lost && n > 0 && n < FLOG_LINECAP)
			n += snprintf(line + n, FLOG_LINECAP - n, ",\"lost\":%lu", (unsigned long)lost);
		if (n > 0 && n < FLOG_LINECAP - 2)
		{
			line[n++] = '}';
			line[n++] = '\n';
			flogWriteLine((size_t)n);
		}
		xSemaphoreGive(lineMx);
	}
}

static void flogWriteLine(size_t n)
{
	File f = LITTLEFS.open(FLOG_FILE, FILE_APPEND);
	if (f)
	{
		size_t sz = f.size();
		f.write((const uint8_t *)line, n);
		f.close();
		if (sz + n > FLOG_MAXFILE)
		{
			LITTLEFS.remove(FLOG_OLD);
			LITTLEFS.rename(FLOG_FILE, FLOG_OLD);
		}
	}
	if (pend && xSemaphoreTake(pendMx, portMAX_DELAY))
	{
		if (pendLen + n > FLOG_PENDCAP) // full: drop the oldest lines
		{
			size_t drop = pendLen + n - FLOG_PENDCAP;
			char *nl = (char *)memchr(pend + drop, '\n', pendLen - drop);
			drop = nl ? (size_t)(nl - pend + 1) : pendLen;
			memmove(pend, pend + drop, pendLen - drop);
			pendLen -= drop;
		}
		memcpy(pend + pendLen, line, n);
		pendLen += n;
		xSemaphoreGive(pendMx);
	}
}

#ifdef FORK_OTA_GITHUB
static void flogUploadTask(void *)
{
	static char err[160];
	size_t n = 0;
	char *copy = NULL;
	if (xSemaphoreTake(pendMx, portMAX_DELAY))
	{
		n = pendLen;
		copy = (char *)heap_caps_malloc(n + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
		if (copy)
			memcpy(copy, pend, n);
		xSemaphoreGive(pendMx);
	}
	if (copy && n)
	{
		time_t t = time(NULL);
		struct tm u;
		gmtime_r(&t, &u);
		char path[64];
		snprintf(path, sizeof(path), "logs/%04d-%02d-%02d/%02d%02d%02d.jsonl", u.tm_year + 1900, u.tm_mon + 1, u.tm_mday, u.tm_hour, u.tm_min, u.tm_sec);
		int code = forkGithubPutFile(config.log_repo, config.log_token, path, (const uint8_t *)copy, n, err, sizeof(err));
		if (code == 201 || code == 200)
		{
			if (xSemaphoreTake(pendMx, portMAX_DELAY)) // remove what was sent; lines added meanwhile stay
			{
				size_t k = n <= pendLen ? n : pendLen;
				memmove(pend, pend + k, pendLen - k);
				pendLen -= k;
				xSemaphoreGive(pendMx);
			}
			upLastOk = t;
			upCount++;
			snprintf(upResult, sizeof(upResult), "OK %02d:%02d UTC, %u bytes to %s (%lu uploads since start)", u.tm_hour, u.tm_min, (unsigned)n, path, (unsigned long)upCount);
		}
		else
			snprintf(upResult, sizeof(upResult), "failed %02d:%02d UTC: %s", u.tm_hour, u.tm_min, err);
	}
	if (copy)
		heap_caps_free(copy);
	upRunning = false;
	vTaskDelete(NULL);
}
#endif

static void flogTask(void *)
{
	bool crashed = (diagResetReason == ESP_RST_PANIC || diagResetReason == ESP_RST_INT_WDT || diagResetReason == ESP_RST_TASK_WDT || diagResetReason == ESP_RST_WDT);
	// 2.42: a crash is written at once. A second crash within 60 s of the restart overwrote the
	// first one's core dump before it was logged (2026-12-06 22:40, 16 in a row 2026-12-07 07:05).
	// The time ("t") can be wrong this early; "up" is right.
	if (crashed)
		flogAppend("crash");
	vTaskDelay(60000 / portTICK_PERIOD_MS); // let Wi-Fi, GPS and the clock settle
	flogAppend(crashed ? "snap" : "boot");
	uint32_t lastSnap = millis();
	uint32_t lastUp = millis();
	bool upSoon = crashed; // send a crash report quickly
	for (;;)
	{
		vTaskDelay(5000 / portTICK_PERIOD_MS);
		flogDrainPackets();
		if (millis() - lastSnap >= FLOG_SNAP_MS)
		{
			lastSnap = millis();
			flogAppend("snap");
		}
#ifdef FORK_OTA_GITHUB
		uint32_t every = (config.log_up_min ? config.log_up_min : 60) * 60000UL;
		bool due = upSoon ? (millis() - lastUp >= 60000UL) : (millis() - lastUp >= every);
		if (due && config.log_up_en && config.log_repo[0] && config.log_token[0] && WiFi.isConnected() && pendLen && !upRunning)
		{
			lastUp = millis();
			upSoon = false;
			upRunning = true;
			if (xTaskCreate(flogUploadTask, "logUpload", 10240, NULL, 1, NULL) != pdPASS)
				upRunning = false;
		}
#endif
	}
}

// "Upload now" from the Hardware page
void forkLogUploadNow()
{
#ifdef FORK_OTA_GITHUB
	flogAppend("snap");
	if (!upRunning && config.log_repo[0] && config.log_token[0] && WiFi.isConnected())
	{
		upRunning = true;
		if (xTaskCreate(flogUploadTask, "logUpload", 10240, NULL, 1, NULL) != pdPASS)
			upRunning = false;
	}
	else
		strlcpy(upResult, WiFi.isConnected() ? "not started (no repository/token, or already running)" : "not started: Wi-Fi client not connected", sizeof(upResult));
#endif
}

// /diaglog: the current file (?old=1: the previous one), streamed from flash as a download
void forkLogRoutes(AsyncWebServer &srv)
{
	srv.on("/diaglog", HTTP_GET, [](AsyncWebServerRequest *r) {
		if (!r->authenticate(config.http_username, config.http_password))
			return r->requestAuthentication();
		const char *fn = r->hasArg("old") ? FLOG_OLD : FLOG_FILE;
		if (!LITTLEFS.exists(fn))
			return r->send(404, "text/plain", "No log yet");
		r->send(LITTLEFS, fn, "text/plain", true);
	});
}

void forkLogBegin()
{
	pendMx = xSemaphoreCreateMutex();
	lineMx = xSemaphoreCreateMutex();
	pend = (char *)heap_caps_malloc(FLOG_PENDCAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
	line = (char *)heap_caps_malloc(FLOG_LINECAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
	fev = (FEv *)heap_caps_malloc(FEV_N * sizeof(FEv), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
	xTaskCreatePinnedToCore(flogTask, "taskLog", 4096, NULL, 1, NULL, 0);
}
