/*
 SM0TGY 2.45: at most two devices on the web pages (Tobias 2026-12-07, punkt 32).

 A device is an IP address. It holds a place while it has made a request within the last 60 s
 (the open pages ask for /status.json every 5 s). A third device gets a short "busy" page
 (HTTP 503) that retries every 30 s, on both web ports (80 pages, 81 live streams). A place is
 free 60 s after its device stopped asking (page closed, phone asleep).

 This handler is added first on both servers, so it sees every request. canHandle() runs only in
 the async_tcp task (both servers), so the table needs no lock; /diag only reads the counters.
 It does not touch OpenCPN (own TCP server) or the log upload (outgoing).
 2.46: also turns on TCP keepalive for every web connection (see canHandle).
*/
#include <Arduino.h>
#include <ESPAsyncWebServer.h>

#define BUSY_PLACES 2
#define BUSY_HOLD_MS 60000UL

static uint32_t placeIp[BUSY_PLACES];
static uint32_t placeSeen[BUSY_PLACES];
static volatile uint32_t busyRefused = 0;

uint32_t forkBusyRefused() { return busyRefused; }

// devices holding a place now
int forkBusyActive()
{
	int n = 0;
	uint32_t now = millis();
	for (int i = 0; i < BUSY_PLACES; i++)
		if (placeIp[i] && now - placeSeen[i] < BUSY_HOLD_MS)
			n++;
	return n;
}

// true = this device may use the pages (and its place is refreshed)
static bool busyAdmit(uint32_t ip)
{
	uint32_t now = millis();
	int freeSlot = -1;
	for (int i = 0; i < BUSY_PLACES; i++)
	{
		if (placeIp[i] == ip)
		{
			placeSeen[i] = now;
			return true;
		}
		if (freeSlot < 0 && (placeIp[i] == 0 || now - placeSeen[i] >= BUSY_HOLD_MS))
			freeSlot = i;
	}
	if (freeSlot < 0)
		return false;
	placeIp[freeSlot] = ip;
	placeSeen[freeSlot] = now;
	return true;
}

static const char BUSY_PAGE[] PROGMEM =
	"<!DOCTYPE html><html><head><meta name=\"viewport\" content=\"width=device-width\">"
	"<meta http-equiv=\"refresh\" content=\"30\"><title>Tracker busy</title></head>"
	"<body style=\"font-family:sans-serif;background:#F7F3E8;color:#2B2B22;text-align:center;padding:40px 16px\">"
	"<h1 style=\"font-size:2em\">Tracker busy</h1>"
	"<p style=\"font-size:1.4em\">At most 2 devices at a time.</p>"
	"<p style=\"font-size:1.2em\">This page tries again every 30 s. A place is free one minute after another device closes its page.</p>"
	"</body></html>";

class ForkBusyHandler : public AsyncWebHandler
{
public:
	bool canHandle(AsyncWebServerRequest *request) override
	{
		AsyncClient *c = request->client();
		if (!c)
			return false;
		// 2.46: TCP keepalive on every web connection. A device that went to sleep with a page open
		// left its connections (and a message stream) established for good: 2026-12-07 18:43 one
		// active device, 9 established, heap 50 -> 38 kB. Probe after 20 s quiet, every 20 s,
		// closed after 3 unanswered (about 80 s); awake devices answer in their TCP stack.
		c->setKeepAlive(20000, 3);
		uint32_t ip = (uint32_t)c->remoteIP();
		if (ip == 0 || busyAdmit(ip))
			return false; // let the normal handlers serve it
		busyRefused++;
		return true; // this device gets the busy page
	}
	void handleRequest(AsyncWebServerRequest *request) override
	{
		AsyncWebServerResponse *r = request->beginResponse_P(503, "text/html", BUSY_PAGE);
		r->addHeader("Retry-After", "30");
		r->addHeader("Cache-Control", "no-store");
		request->send(r);
	}
};

static ForkBusyHandler busy80, busy81;

// call before any other handler is added
void forkBusyBegin(AsyncWebServer &pages, AsyncWebServer &live)
{
	pages.addHandler(&busy80);
	live.addHandler(&busy81);
}
