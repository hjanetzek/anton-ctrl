/*
 * hostcompat.h - force-included (-include) into every source of the Linux
 * host build of the Electra One mk1 firmware.
 *
 * Differences between the Teensy toolchain (newlib, arm-none-eabi) and the
 * host's glibc that are easier to bridge here than in each header.
 * The idea is from cynthian/port host/shim/hostcompat.h, at 11dc641.
 */
#pragma once

#ifndef ELECTRA_HOST
#define ELECTRA_HOST 1
#endif

/* glibc declares exp10(), strcasecmp() etc. only with _GNU_SOURCE, which g++
 * defines; for C sources too */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
