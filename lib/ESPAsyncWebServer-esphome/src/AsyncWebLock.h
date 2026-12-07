/*
 SM0TGY 2.42: one lock for the websocket and event-source clients.

 The application sends from its own tasks (taskAPRS: Packets, taskGPS: GNSS, messages) while the
 async_tcp task adds clients, removes them on disconnect and works their queues (onAck, onData,
 onPoll). The library had no lock, so a client could be deleted while another task was using it
 (crash 2026-12-07 16:16 with Packets open on four devices: _onData on a disconnected client,
 followed by a corrupt heap).

 Every public and callback method of AsyncWebSocket(Client) and AsyncEventSource(Client) takes this
 recursive mutex first. Recursive, because a callback may close a client, which calls back into the
 library in the same task. Order is always this lock first, then the LwIP core lock (taken inside
 AsyncTCP), and AsyncTCP calls our callbacks without holding the core lock, so the two cannot
 deadlock.
*/
#pragma once
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

SemaphoreHandle_t asyncWebLockHandle();

class ForkWebLockGuard
{
public:
  ForkWebLockGuard() { xSemaphoreTakeRecursive(asyncWebLockHandle(), portMAX_DELAY); }
  ~ForkWebLockGuard() { xSemaphoreGiveRecursive(asyncWebLockHandle()); }
  ForkWebLockGuard(const ForkWebLockGuard &) = delete;
  ForkWebLockGuard &operator=(const ForkWebLockGuard &) = delete;
};

#define AWS_LOCK() ForkWebLockGuard _awsGuard
