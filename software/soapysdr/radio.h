/* Spectra SDR: small C interface to the Analog Devices AD9361 driver.
 * SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct ad9361_rf_phy;

struct radio_config {
    uint8_t  id;            /* passed back to spectra_spi_*() */
    int      two_channels;  /* 0: 1T1R on RX1/TX1, 1: 2T2R */
    uint64_t rx_lo, tx_lo;  /* Hz */
    uint8_t  rx_clk_delay, rx_data_delay, tx_clk_delay, tx_data_delay;
};

/* All functions return 0, or a negative error. */
int  radio_init(struct ad9361_rf_phy **phy, const struct radio_config *cfg);
void radio_free(struct ad9361_rf_phy *phy);

int radio_set_rate(struct ad9361_rf_phy *phy, uint32_t rate);
int radio_get_rate(struct ad9361_rf_phy *phy, uint32_t *rate);
int radio_set_bandwidth(struct ad9361_rf_phy *phy, int tx, uint32_t hz);
int radio_get_bandwidth(struct ad9361_rf_phy *phy, int tx, uint32_t *hz);
int radio_set_lo(struct ad9361_rf_phy *phy, int tx, uint64_t hz);
int radio_get_lo(struct ad9361_rf_phy *phy, int tx, uint64_t *hz);
int radio_set_agc(struct ad9361_rf_phy *phy, int ch, int on);
int radio_set_rx_gain(struct ad9361_rf_phy *phy, int ch, int db);
int radio_get_rx_gain(struct ad9361_rf_phy *phy, int ch, int *db);
int radio_set_tx_attenuation(struct ad9361_rf_phy *phy, int ch, uint32_t mdb);

/* Test modes, used to find the timing of the FPGA <-> AD9361 interface. */
int radio_set_delay(struct ad9361_rf_phy *phy, int tx, uint8_t clk, uint8_t data);
int radio_prbs_rx(struct ad9361_rf_phy *phy, int on);
int radio_loopback(struct ad9361_rf_phy *phy, int on);

/* Provided by the plugin. Return 0, or -1 on error. */
int spectra_spi_write(uint8_t id, uint16_t reg, uint8_t value);
int spectra_spi_read(uint8_t id, uint16_t reg, uint8_t *value);

#ifdef __cplusplus
}
#endif
