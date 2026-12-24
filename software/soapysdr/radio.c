/* Spectra SDR: small C interface to the Analog Devices AD9361 driver.
 * SPDX-License-Identifier: BSD-2-Clause */
#include "radio.h"

#include <stdlib.h>
#include <unistd.h>

/* AD9361 defaults and FIR filters from LiteX-M2SDR. */
#include "libm2sdr/m2sdr_config.h"

#define TCXO_HZ           40000000  /* this board's clock (LiteX-M2SDR: 38.4 MHz) */
#define FIR_BELOW_HZ       2500000  /* the ADC can't run slowly enough without the FIR */

/* ---- Hooks called by the AD9361 driver ---- */

int spi_write_then_read(struct spi_device *spi, const unsigned char *tx, unsigned n_tx,
                        unsigned char *rx, unsigned n_rx)
{
    if (n_tx == 3 && n_rx == 0)
        return spectra_spi_write(spi->id_no, ((tx[0] & 0x03) << 8) | tx[1], tx[2]);
    if (n_tx == 2 && n_rx >= 1) {
        /* Several bytes: the address counts down. */
        uint16_t reg = ((tx[0] & 0x03) << 8) | tx[1];
        for (unsigned i = 0; i < n_rx; i++)
            if (spectra_spi_read(spi->id_no, reg - i, &rx[i]) != 0)
                return -1;
        return 0;
    }
    return -1;
}

void udelay(unsigned long us) { usleep(us); }
void mdelay(unsigned long ms) { usleep(ms * 1000); }
unsigned long msleep_interruptible(unsigned int ms) { usleep(ms * 1000); return 0; }
bool gpio_is_valid(int number) { (void)number; return false; }  /* reset is done by the plugin */
void gpio_set_value(unsigned gpio, int value) { (void)gpio; (void)value; }

/* ---- Interface ---- */

int radio_init(struct ad9361_rf_phy **phy, const struct radio_config *cfg)
{
    AD9361_InitParam p = default_init_param;
    p.id_no                          = cfg->id;
    p.reference_clk_rate             = TCXO_HZ;
    p.two_rx_two_tx_mode_enable      = cfg->two_channels;
    p.two_t_two_r_timing_enable      = cfg->two_channels;
    p.one_rx_one_tx_mode_use_rx_num  = 1;
    p.one_rx_one_tx_mode_use_tx_num  = 1;
    p.rx_synthesizer_frequency_hz    = cfg->rx_lo;
    p.tx_synthesizer_frequency_hz    = cfg->tx_lo;
    p.tx_attenuation_mdB             = 89750;   /* don't transmit until a gain is set */
    p.rx_data_clock_delay            = cfg->rx_clk_delay;
    p.rx_data_delay                  = cfg->rx_data_delay;
    p.tx_fb_clock_delay              = cfg->tx_clk_delay;
    p.tx_data_delay                  = cfg->tx_data_delay;
    *phy = NULL;
    return ad9361_init(phy, &p, 1);
}

void radio_free(struct ad9361_rf_phy *phy)
{
    if (!phy)
        return;
    /* The driver has no cleanup function. */
    for (int i = 0; i < NUM_AD9361_CLKS; i++) {
        free(phy->clks[i]);
        free(phy->ref_clk_scale[i]);
    }
    free(phy->clk_data.clks);
    free(phy->spi);
    free(phy->clk_refin);
    free(phy->pdata);
    free(phy);
}

int radio_set_rate(struct ad9361_rf_phy *phy, uint32_t rate)
{
    int rc;
    const int fir = rate < FIR_BELOW_HZ;

    /* Switch the filters at a rate that works both with and without them. */
    if (fir == phy->bypass_rx_fir) {
        rc = ad9361_set_tx_sampling_freq(phy, FIR_BELOW_HZ);
        if (rc < 0) return rc;
        if (fir) {
            AD9361_RXFIRConfig rx = rx_fir_config_dec4;
            rx.rx_gain = -12;   /* unity gain with these coefficients */
            rc = ad9361_set_rx_fir_config(phy, rx);
            if (rc < 0) return rc;
            rc = ad9361_set_tx_fir_config(phy, tx_fir_config_int4);
            if (rc < 0) return rc;
        }
        rc = ad9361_set_trx_fir_en_dis(phy, fir);
        if (rc < 0) return rc;
    }
    return ad9361_set_tx_sampling_freq(phy, rate);  /* sets RX and TX */
}

int radio_get_rate(struct ad9361_rf_phy *phy, uint32_t *rate)
{
    return ad9361_get_rx_sampling_freq(phy, rate);
}

int radio_set_bandwidth(struct ad9361_rf_phy *phy, int tx, uint32_t hz)
{
    return tx ? ad9361_set_tx_rf_bandwidth(phy, hz) : ad9361_set_rx_rf_bandwidth(phy, hz);
}

int radio_get_bandwidth(struct ad9361_rf_phy *phy, int tx, uint32_t *hz)
{
    return tx ? ad9361_get_tx_rf_bandwidth(phy, hz) : ad9361_get_rx_rf_bandwidth(phy, hz);
}

int radio_set_lo(struct ad9361_rf_phy *phy, int tx, uint64_t hz)
{
    return tx ? ad9361_set_tx_lo_freq(phy, hz) : ad9361_set_rx_lo_freq(phy, hz);
}

int radio_get_lo(struct ad9361_rf_phy *phy, int tx, uint64_t *hz)
{
    return tx ? ad9361_get_tx_lo_freq(phy, hz) : ad9361_get_rx_lo_freq(phy, hz);
}

int radio_set_agc(struct ad9361_rf_phy *phy, int ch, int on)
{
    return ad9361_set_rx_gain_control_mode(phy, ch, on ? RF_GAIN_SLOWATTACK_AGC : RF_GAIN_MGC);
}

int radio_set_rx_gain(struct ad9361_rf_phy *phy, int ch, int db)
{
    return ad9361_set_rx_rf_gain(phy, ch, db);
}

int radio_get_rx_gain(struct ad9361_rf_phy *phy, int ch, int *db)
{
    int32_t v = 0;
    int rc = ad9361_get_rx_rf_gain(phy, ch, &v);
    *db = v;
    return rc;
}

int radio_set_tx_attenuation(struct ad9361_rf_phy *phy, int ch, uint32_t mdb)
{
    return ad9361_set_tx_attenuation(phy, ch, mdb);
}

int radio_set_delay(struct ad9361_rf_phy *phy, int tx, uint8_t clk, uint8_t data)
{
    int rc;
    ad9361_ensm_force_state(phy, ENSM_STATE_ALERT);
    rc = ad9361_spi_write(phy->spi, tx ? REG_TX_CLOCK_DATA_DELAY : REG_RX_CLOCK_DATA_DELAY,
                          tx ? FB_CLK_DELAY(clk) | TX_DATA_DELAY(data) : DATA_CLK_DELAY(clk) | RX_DATA_DELAY(data));
    ad9361_ensm_force_state(phy, ENSM_STATE_FDD);
    return rc;
}

int radio_prbs_rx(struct ad9361_rf_phy *phy, int on)
{
    return ad9361_bist_prbs(phy, on ? BIST_INJ_RX : BIST_DISABLE);
}

int radio_loopback(struct ad9361_rf_phy *phy, int on)
{
    return ad9361_bist_loopback(phy, on);
}
