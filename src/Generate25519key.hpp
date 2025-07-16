#ifndef GENERATE25519KEY_HPP
#define GENERATE25519KEY_HPP

#include <random>
#include <esp_random.h>
#include <monocypher.h>
#include <string.h>

void generate25519key(uint8_t *buffer);

#endif