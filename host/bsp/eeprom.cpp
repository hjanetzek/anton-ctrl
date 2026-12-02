/*
 * eeprom.cpp - the Teensy's 4 KB EEPROM (firmware-mk1/bsp/eeprom.h) in a
 * host file, read at the first access and written through. An absent file
 * reads as erased (0xFF), as a new unit.
 */
#include "eeprom.h"
#include "hostapi.h"

#include <errno.h>

#include <stdio.h>
#include <string.h>
#include <string>

#define EEPROM_SIZE 4096

static std::string eepromFile;
static uint8_t eeprom[EEPROM_SIZE];
static bool loaded = false;

void hostEepromSetFile(const char *path)
{
    eepromFile = path ? path : "";
    loaded = false;
}

static void load(void)
{
    if (loaded) {
        return;
    }
    loaded = true;
    memset(eeprom, 0xFF, sizeof(eeprom));
    if (eepromFile.empty()) {
        return;
    }
    if (FILE *f = fopen(eepromFile.c_str(), "rb")) {
        size_t n = fread(eeprom, 1, sizeof(eeprom), f);
        (void)n;
        fclose(f);
    }
}

static void store(void)
{
    if (eepromFile.empty()) {
        return;
    }
    if (FILE *f = fopen(eepromFile.c_str(), "wb")) {
        fwrite(eeprom, 1, sizeof(eeprom), f);
        fclose(f);
    } else {
        hostLogf("%s: %s", eepromFile.c_str(), strerror(errno));
    }
}

extern "C" {
void eeprom_initialize(void)
{
    load();
}

uint8_t eeprom_read_byte(const uint8_t *addr)
{
    load();
    uintptr_t a = (uintptr_t)addr;
    return a < EEPROM_SIZE ? eeprom[a] : 0xFF;
}

uint16_t eeprom_read_word(const uint16_t *addr)
{
    const uint8_t *p = (const uint8_t *)addr;
    return eeprom_read_byte(p) | (eeprom_read_byte(p + 1) << 8);
}

uint32_t eeprom_read_dword(const uint32_t *addr)
{
    const uint8_t *p = (const uint8_t *)addr;
    return eeprom_read_word((const uint16_t *)p)
           | ((uint32_t)eeprom_read_word((const uint16_t *)(p + 2)) << 16);
}

void eeprom_read_block(void *buf, const void *addr, uint32_t len)
{
    for (uint32_t i = 0; i < len; i++) {
        ((uint8_t *)buf)[i] = eeprom_read_byte((const uint8_t *)addr + i);
    }
}

int eeprom_is_ready(void)
{
    return 1;
}

void eeprom_write_byte(uint8_t *addr, uint8_t value)
{
    load();
    uintptr_t a = (uintptr_t)addr;
    if (a < EEPROM_SIZE && eeprom[a] != value) {
        eeprom[a] = value;
        store();
    }
}

void eeprom_write_word(uint16_t *addr, uint16_t value)
{
    uint8_t *p = (uint8_t *)addr;
    eeprom_write_byte(p, value & 0xFF);
    eeprom_write_byte(p + 1, value >> 8);
}

void eeprom_write_dword(uint32_t *addr, uint32_t value)
{
    uint8_t *p = (uint8_t *)addr;
    eeprom_write_word((uint16_t *)p, value & 0xFFFF);
    eeprom_write_word((uint16_t *)(p + 2), value >> 16);
}

void eeprom_write_block(const void *buf, void *addr, uint32_t len)
{
    for (uint32_t i = 0; i < len; i++) {
        eeprom_write_byte((uint8_t *)addr + i, ((const uint8_t *)buf)[i]);
    }
}
}
