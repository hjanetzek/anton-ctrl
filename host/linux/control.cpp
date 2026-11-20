/*
 * control.cpp - the UDP control port (see control.h).
 *
 *   ping           -> pong
 *   uptime         -> seconds, main loop passes, timer calls, longest pass
 *   tasks          -> each firmware task: runs, last run, longest run
 *   log [N]        -> the last N (20) lines of the firmware log
 *   quit           -> bye, and the program ends
 */
#include "control.h"
#include "hostapi.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

LoopStats loopStats = {};
volatile bool quitRequested = false;

static int controlSocket = -1;

bool controlOpen(unsigned port)
{
    controlSocket = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (controlSocket < 0) {
        perror("control: socket");
        return false;
    }
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(controlSocket, (sockaddr *)&address, sizeof address) < 0) {
        fprintf(stderr, "control: cannot bind to UDP port %u: %s\n", port, strerror(errno));
        close(controlSocket);
        controlSocket = -1;
        return false;
    }
    fprintf(stderr, "host: control port 127.0.0.1:%u\n", port);
    return true;
}

void controlClose(void)
{
    if (controlSocket >= 0) {
        close(controlSocket);
        controlSocket = -1;
    }
}

static timespec startTime = {};

void controlStartClock(void)
{
    clock_gettime(CLOCK_MONOTONIC, &startTime);
}

static double uptimeSeconds(void)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (now.tv_sec - startTime.tv_sec) + (now.tv_nsec - startTime.tv_nsec) / 1e9;
}

static std::string handle(const char *command)
{
    char word[32] = "";
    int argument = -1;
    sscanf(command, "%31s %d", word, &argument);

    if (strcmp(word, "ping") == 0) {
        return "pong";
    }
    if (strcmp(word, "uptime") == 0) {
        HostStats stats = hostStats();
        char reply[256];
        snprintf(reply,
                 sizeof reply,
                 "uptime %.3f loops %llu timers %llu longest-pass-us %u heap %zu heap-peak %zu",
                 uptimeSeconds(),
                 (unsigned long long)loopStats.passes,
                 (unsigned long long)stats.timerCalls,
                 loopStats.longestPassUs,
                 hostHeapUsed(),
                 hostHeapPeak());
        return reply;
    }
    if (strcmp(word, "tasks") == 0) {
        return hostTaskReport();
    }
    if (strcmp(word, "log") == 0) {
        return hostLogTail(argument > 0 ? argument : 20);
    }
    if (strcmp(word, "quit") == 0) {
        quitRequested = true;
        return "bye";
    }
    return std::string("error: unknown command: ") + command;
}

void controlPoll(void)
{
    if (controlSocket < 0) {
        return;
    }
    for (;;) {
        char buffer[1500];
        sockaddr_in sender;
        socklen_t senderLength = sizeof sender;
        ssize_t length = recvfrom(
            controlSocket, buffer, sizeof buffer - 1, 0, (sockaddr *)&sender, &senderLength);
        if (length <= 0) {
            return;
        }
        buffer[length] = '\0';
        while (length > 0 && (buffer[length - 1] == '\n' || buffer[length - 1] == '\r')) {
            buffer[--length] = '\0';
        }
        std::string reply = handle(buffer);
        sendto(controlSocket, reply.data(), reply.size(), 0, (sockaddr *)&sender, senderLength);
    }
}
