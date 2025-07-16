#ifndef GENERATE25519KEY_CPP
#define GENERATE25519KEY_CPP

#include <random>
#include <esp_random.h>
#include <monocypher.c>
#include <string.h>

#include <Generate25519key.hpp>

void clamp_secret(uint8_t *secret){
    secret[0] &= 248;
    secret[31] &= 127;
    secret[31] |= 64;
}

/**
 * Generate a 25519 key and store it in the buffer
 * @param buffer - the buffer to store the key (32 bytes)
 */
void random_bytes(uint8_t *buffer, size_t size){
    for (int i = 0; i < size; i++) {
        uint32_t random = esp_random();
        uint8_t random_byte = random & 0xFF;
        buffer[i] = random_byte;
    }
}

void generate25519key(uint8_t *buffer){
    uint8_t secret[32];
    random_bytes(secret, 32);
    clamp_secret(secret);

    uint8_t public_key[32];
    crypto_x25519_public_key(buffer, secret);
}

#endif