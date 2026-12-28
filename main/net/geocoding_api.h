/*
 * geocoding_api.h
 *
 * Online geocoding using Open-Meteo Geocoding API (free, no API key required)
 * Worldwide coverage - searches by city name, postal code, or address
 */

#ifndef GEOCODING_API_H
#define GEOCODING_API_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "geo_parse.h"   /* geocode_result_t, MAX_GEOCODE_RESULTS */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Search for locations by city name, postal code or address. Up to MAX_GEOCODE_RESULTS, largest
 * population first, each with name, first-level area, country code, IANA zone (when the service
 * names one) and coordinates. results must have room for MAX_GEOCODE_RESULTS; result_count
 * receives the number found (0 if none, which is not an error). ESP_ERR_NO_MEM when there is no
 * room for the request. Call with the network lock held.
 */
esp_err_t geocoding_search(const char *search_query, geocode_result_t *results, uint8_t *result_count);

#ifdef __cplusplus
}
#endif

#endif // GEOCODING_API_H
