/*
 SM0TGY 2.37: NMEA output for chart plotters (OpenCPN).

 TCP server (default port 10110). Each connected client receives:
  - the tracker's own GNSS sentences as they arrive (optional), so the plotter shows own ship;
  - every heard APRS station with a position as $GPWPL,lat,N,lon,E,NAME*hh.

 OpenCPN (checked in its source, model/src/ais_decoder.cpp, master 2026-11): with
 Options > Ships > AIS Targets > "Use WPL position messages" set to "APRS position report",
 a $--WPL sentence becomes an AIS target of class "APRS Position Report" named after the
 waypoint (max 20 characters); MMSI 1993xxxxx is derived from the name, course and speed
 from successive positions. The sentence must have a correct checksum and a two-letter talker
 ($GP...); Kenwood's $PKWDWPL is not recognised.

 OpenCPN marks targets lost after 8 min and removes them after 10 min (defaults), so stations
 heard within the last 60 min are sent again every 5 min. Objects and items are sent under their
 own name. Stations from APRS-IS are included only when enabled.

 Everything runs in its own task; other tasks only put GNSS lines into a ring buffer.
*/
#include <Arduino.h>
#include <WiFi.h>
#include "freertos/ringbuf.h"
#include "esp_heap_caps.h"
#include "webservice.h"
#include <parse_aprs.h>

extern bool getPkgListCopy(int idx, pkgListType *out, char *raw, size_t cap);

#define NMEAOUT_MAXCLI 2
#define NMEAOUT_FRESH_S 3600   // stations heard within this time are sent
#define NMEAOUT_RESEND_MS 300000UL

static RingbufHandle_t nmeaRb = NULL;
static WiFiServer *nmeaSrv = NULL;
static uint16_t nmeaSrvPort = 0;
static WiFiClient nmeaCli[NMEAOUT_MAXCLI];
static bool nmeaCliNew[NMEAOUT_MAXCLI];
static volatile uint8_t nmeaCliCount = 0;
static volatile uint32_t nmeaWplSent = 0;
static time_t *seenTime = NULL;      // per pkgList index: time and count last sent
static unsigned int *seenPkg = NULL;
static struct pbuf_t *nmeaPb = NULL; // parser buffer, only used by this task

uint8_t nmeaOutClients() { return nmeaCliCount; }
uint32_t nmeaOutWplCount() { return nmeaWplSent; }

// Called from the GNSS task with one received line (may end in CR/LF).
void nmeaOutGps(const char *line, size_t len)
{
	if (nmeaRb == NULL || !config.nmea_out_en || !config.nmea_out_gps || nmeaCliCount == 0)
		return;
	while (len && (line[len - 1] == '\r' || line[len - 1] == '\n'))
		len--;
	if (len < 7 || line[0] != '$' || len > 100)
		return;
	xRingbufferSend(nmeaRb, line, len, 0); // never wait; drop when full
}

static void nmeaWriteAll(const char *s, size_t n, int only = -1)
{
	for (int i = 0; i < NMEAOUT_MAXCLI; i++)
	{
		if (only >= 0 && i != only)
			continue;
		if (nmeaCli[i] && nmeaCli[i].connected())
			nmeaCli[i].write((const uint8_t *)s, n);
	}
}

static size_t nmeaFinish(char *buf, size_t cap)
{
	uint8_t cs = 0;
	for (const char *p = buf + 1; *p; p++)
		cs ^= (uint8_t)*p;
	size_t n = strlen(buf);
	snprintf(buf + n, cap - n, "*%02X\r\n", cs);
	return strlen(buf);
}

// Parse a TNC2 line from the heard list (same field setup as the Heard page) and make a WPL sentence.
static bool nmeaMakeWpl(const char *raw, size_t rawLen, char *out, size_t cap)
{
	const char *gt = strchr(raw, '>');
	const char *colon = strchr(raw, ':');
	if (!gt || !colon || colon < gt)
		return false;
	int startDst = gt - raw;
	int startInfo = colon - raw;
	if (startDst < 3 || startDst > 9)
		return false;
	memset(nmeaPb, 0, sizeof(struct pbuf_t));
	nmeaPb->buf_len = 300;
	nmeaPb->packet_len = rawLen;
	strncpy((char *)nmeaPb->data, raw, rawLen < sizeof(nmeaPb->data) ? rawLen : sizeof(nmeaPb->data) - 1);
	const char *comma = strchr(raw, ',');
	int endSsid = comma ? (int)(comma - raw) : -1;
	if (endSsid < 5 || endSsid > startInfo)
		endSsid = startInfo;
	const char *dash = strchr(gt, '-');
	int startDstSsid = dash ? (int)(dash - raw) : -1;
	if (startDstSsid > startDst && startDstSsid < startDst + 10 && startDstSsid < endSsid)
		nmeaPb->dstcall_end_or_ssid = &nmeaPb->data[startDstSsid];
	else
		nmeaPb->dstcall_end_or_ssid = &nmeaPb->data[endSsid];
	nmeaPb->info_start = &nmeaPb->data[startInfo + 1];
	nmeaPb->dstname = &nmeaPb->data[startDst + 1];
	nmeaPb->dstname_len = endSsid - startDst;
	nmeaPb->dstcall_end = &nmeaPb->data[endSsid];
	nmeaPb->srccall_end = &nmeaPb->data[startDst];
	ParseAPRS parser;
	if (!parser.parse_aprs(nmeaPb) || !(nmeaPb->flags & F_HASPOS))
		return false;

	char name[21];
	size_t nl = 0;
	if ((nmeaPb->packettype & (T_OBJECT | T_ITEM)) && nmeaPb->srcname && nmeaPb->srcname_len > 0 && nmeaPb->srcname_len < 10)
	{
		for (int k = 0; k < nmeaPb->srcname_len && nl < 20; k++)
			name[nl++] = nmeaPb->srcname[k];
		while (nl && name[nl - 1] == ' ') // object names are space padded
			nl--;
	}
	else
	{
		for (int k = 0; k < startDst && nl < 20; k++)
			name[nl++] = raw[k];
	}
	name[nl] = 0;
	for (size_t k = 0; k < nl; k++) // keep the sentence parseable
		if (name[k] == ',' || name[k] == '*' || name[k] == '$' || (uint8_t)name[k] < 0x20 || (uint8_t)name[k] > 0x7e)
			name[k] = '_';
	if (nl == 0)
		return false;

	double lat = nmeaPb->lat, lon = nmeaPb->lng; // degrees (pbuf_fill_pos)
	char ns = lat < 0 ? 'S' : 'N', ew = lon < 0 ? 'W' : 'E';
	lat = fabs(lat);
	lon = fabs(lon);
	int latD = (int)lat, lonD = (int)lon;
	double latM = (lat - latD) * 60.0, lonM = (lon - lonD) * 60.0;
	snprintf(out, cap - 8, "$GPWPL,%02d%07.4f,%c,%03d%07.4f,%c,%s", latD, latM, ns, lonD, lonM, ew, name);
	nmeaFinish(out, cap);
	return true;
}

// Send heard stations: changed ones to all clients (only=-1, all=false), or every fresh one
// (all=true) to one client or to all.
static void nmeaSendStations(bool all, int only)
{
	static char raw[300];
	static char wpl[96];
	time_t now = time(NULL);
	for (int i = 0; i < PKGLISTSIZE; i++)
	{
		pkgListType pkg;
		if (!getPkgListCopy(i, &pkg, raw, sizeof(raw)) || pkg.time == 0)
			continue;
		bool changed = (pkg.time != seenTime[i] || pkg.pkg != seenPkg[i]);
		if (only < 0)
		{
			seenTime[i] = pkg.time;
			seenPkg[i] = pkg.pkg;
		}
		if (!all && !changed)
			continue;
		if (all && (now - pkg.time) > NMEAOUT_FRESH_S)
			continue;
		if (pkg.channel && !config.nmea_out_inet) // channel 1 = APRS-IS
			continue;
		if (nmeaMakeWpl(raw, strlen(raw), wpl, sizeof(wpl)))
		{
			nmeaWriteAll(wpl, strlen(wpl), only);
			nmeaWplSent++;
		}
	}
}

static void nmeaStop()
{
	for (int i = 0; i < NMEAOUT_MAXCLI; i++)
		if (nmeaCli[i])
			nmeaCli[i].stop();
	if (nmeaSrv)
	{
		nmeaSrv->end();
		delete nmeaSrv;
		nmeaSrv = NULL;
	}
	nmeaSrvPort = 0;
	nmeaCliCount = 0;
}

static void taskNmeaOut(void *)
{
	static char line[104];
	uint32_t lastScan = 0, lastResend = 0;
	bool first = true;
	for (;;)
	{
		bool netUp = WiFi.isConnected() || (WiFi.getMode() & WIFI_MODE_AP);
		if (!config.nmea_out_en || !netUp)
		{
			if (nmeaSrv)
				nmeaStop();
			vTaskDelay(1000 / portTICK_PERIOD_MS);
			continue;
		}
		uint16_t port = config.nmea_out_port ? config.nmea_out_port : 10110;
		if (nmeaSrv == NULL || nmeaSrvPort != port)
		{
			nmeaStop();
			nmeaSrv = new WiFiServer(port);
			nmeaSrv->begin();
			nmeaSrv->setNoDelay(true);
			nmeaSrvPort = port;
		}
		// new connections
		WiFiClient c = nmeaSrv->accept();
		if (c)
		{
			int slot = -1;
			for (int i = 0; i < NMEAOUT_MAXCLI; i++)
				if (!nmeaCli[i] || !nmeaCli[i].connected())
				{
					slot = i;
					break;
				}
			if (slot < 0)
				c.stop();
			else
			{
				nmeaCli[slot].stop();
				nmeaCli[slot] = c;
				nmeaCli[slot].setNoDelay(true);
				nmeaCliNew[slot] = true;
			}
		}
		uint8_t n = 0;
		for (int i = 0; i < NMEAOUT_MAXCLI; i++)
		{
			if (nmeaCli[i] && !nmeaCli[i].connected())
				nmeaCli[i].stop();
			if (nmeaCli[i] && nmeaCli[i].connected())
			{
				n++;
				while (nmeaCli[i].available()) // plotters may send; ignore
					nmeaCli[i].read();
			}
		}
		nmeaCliCount = n;
		// own GNSS sentences
		size_t sz;
		char *item;
		while ((item = (char *)xRingbufferReceive(nmeaRb, &sz, 0)) != NULL)
		{
			if (n && sz < sizeof(line) - 2)
			{
				memcpy(line, item, sz);
				line[sz++] = '\r';
				line[sz++] = '\n';
				nmeaWriteAll(line, sz);
			}
			vRingbufferReturnItem(nmeaRb, item);
		}
		if (first)
		{
			nmeaSendStations(false, -1); // record what is already in the list
			first = false;
		}
		// newly connected clients get all stations heard in the last hour
		for (int i = 0; i < NMEAOUT_MAXCLI; i++)
			if (nmeaCliNew[i])
			{
				nmeaCliNew[i] = false;
				if (nmeaCli[i].connected())
					nmeaSendStations(true, i);
			}
		if (millis() - lastScan > 2000)
		{
			lastScan = millis();
			if (n && millis() - lastResend > NMEAOUT_RESEND_MS)
			{
				lastResend = millis();
				nmeaSendStations(true, -1);
			}
			else
				nmeaSendStations(false, -1);
		}
		vTaskDelay(50 / portTICK_PERIOD_MS);
	}
}

void nmeaOutBegin()
{
	if (nmeaRb)
		return;
	seenTime = (time_t *)heap_caps_calloc(PKGLISTSIZE, sizeof(time_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
	seenPkg = (unsigned int *)heap_caps_calloc(PKGLISTSIZE, sizeof(unsigned int), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
	nmeaPb = (struct pbuf_t *)heap_caps_calloc(1, sizeof(struct pbuf_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
	if (!seenTime || !seenPkg || !nmeaPb)
		return;
	nmeaRb = xRingbufferCreate(2048, RINGBUF_TYPE_NOSPLIT);
	if (nmeaRb == NULL)
		return;
	xTaskCreatePinnedToCore(taskNmeaOut, "taskNmeaOut", 4096, NULL, 1, NULL, 0);
}
