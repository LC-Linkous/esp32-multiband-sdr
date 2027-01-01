// SPDX-License-Identifier: GPL-3.0-only
/*
 * Receiver control: PLL, LO divider, gain, low-pass and capture unit. See
 * radio.h for the sources of the register information.
 */
#include "health.h"
#include "radio.h"
#include "esp_attr.h"
#include "esp_event.h"
#include "esp_rom_sys.h"
#include "esp_wifi.h"
#include "heap_memory_layout.h"
#include "nvs_flash.h"

/* Exclude the sample banks from the heap. */
SOC_RESERVE_MEMORY_REGION(0x40820000, 0x40860000, sdr_samples);

/* SRAM bank ownership, CPU or capture unit. */
#define OWNER 0x60095004

/* Capture unit control. */
#define CTRL 0x600a9004
#define CIRCULAR 0x24000
#define RUN BIT(31)
#define SOURCE 0x600a9014
#define SOURCE_IQ (1 << 6 | 2 << 12 | 3 << 18)

/* Clocks of the capture unit. */
#define CLOCK_A 0x600a9804
#define CLOCK_B 0x600a980c
#define CLOCK_C 0x600a9814

/* Gain: index in bits 24-31, maximum index in bits 8-14 (read only). */
#define GAIN 0x600a702c
#define GAIN_MANUAL BIT(23)

/* Analog registers are accessed through an internal I2C bus, host 1. */
#define ANALOG_HOST 1
#define FILTER_BLOCK 0x67
#define FILTER_REG 4 /* I, the next one is Q */
#define FILTER_MASK 63u
#define LO_BLOCK 0x62
#define LO_REG 16
#define LO_DIVIDER 8u

/* The ADC always runs at 80 MS/s. This is the rate of the stored samples. */
uint32_t radio_rate = RATE_16M;

/* Register values before modification. */
static uint32_t owner;
static uint8_t normal_filter[2];

/* Return from the calling function if @call fails. */
#define CHECK(call)                       \
	do {                              \
		const esp_err_t e = call; \
		if (e)                    \
			return e;         \
	} while (0)

/**
 * radio_init() - start the Wi-Fi driver to power up and calibrate the receiver
 *
 * Promiscuous mode keeps the receiver powered. The sequence is that of
 * https://github.com/LC-Linkous/yet-another-esp32-sdr, firmware/sdr-xw,
 * main/families/c5_c6_c61/receiver.c, app_main().
 *
 * Return: error of the step that was last passed to health_step().
 */
esp_err_t radio_init(void)
{
	const wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
	esp_err_t err;

	health_step(STEP_SETTINGS);
	err = nvs_flash_init();
	if (err == ESP_ERR_NVS_NO_FREE_PAGES ||
	    err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
		CHECK(nvs_flash_erase());
		err = nvs_flash_init();
	}
	CHECK(err);
	health_step(STEP_WIFI);
	CHECK(esp_event_loop_create_default());
	CHECK(esp_wifi_init(&config));
	CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
	CHECK(esp_wifi_set_mode(WIFI_MODE_NULL));
	CHECK(esp_wifi_start());
	CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
	CHECK(esp_wifi_set_promiscuous(true));
	CHECK(esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE));

	health_step(STEP_RADIO);
	owner = REG_READ(OWNER);
	for (int i = 0; i < 2; i++)
		normal_filter[i] = rom_chip_i2c_readReg(FILTER_BLOCK,
							ANALOG_HOST,
							FILTER_REG + i);
	return ESP_OK;
}

int radio_max_gain(void)
{
	return REG_READ(GAIN) >> 8 & 127;
}

/*
 * With the divider bit set, the main LO is 5/6 of the PLL frequency, otherwise
 * 6/6. Weaker ratios are present in both cases, see tuning.h.
 */
static void lo_divider(bool on)
{
	unsigned int r = rom_chip_i2c_readReg(LO_BLOCK, ANALOG_HOST, LO_REG);

	r = on ? r | LO_DIVIDER : r & ~LO_DIVIDER;
	rom_chip_i2c_writeReg(LO_BLOCK, ANALOG_HOST, LO_REG, r);
}

/* Set the bandwidth of the analog low-pass. A lower code is wider. */
static void filter(unsigned int code)
{
	for (int reg = FILTER_REG; reg < FILTER_REG + 2; reg++) {
		unsigned int r;

		r = rom_chip_i2c_readReg(FILTER_BLOCK, ANALOG_HOST, reg);
		r = (r & ~FILTER_MASK) | code;
		rom_chip_i2c_writeReg(FILTER_BLOCK, ANALOG_HOST, reg, r);
	}
}

/**
 * radio_wide() - set the low-pass to approx. 54 MHz, for 80 MS/s
 *
 * Context: after radio_tune(), which sets the bandwidth to approx. 15 MHz.
 */
void radio_wide(void)
{
	filter(0);
}

/**
 * radio_hop() - change the PLL frequency and the LO divider only
 * @pll_khz: PLL frequency, kHz
 * @divider: LO divider bit, see tuning.h
 *
 * Takes less time than radio_tune(), which has to be called once before.
 */
void radio_hop(uint32_t pll_khz, bool divider)
{
	/* The PHY library expects the default divider setting. */
	lo_divider(false);
	phy_set_freq(pll_khz / 1000, pll_khz % 1000);
	lo_divider(divider);
	esp_rom_delay_us(300);
}

/* radio_gain() - set a fixed gain, limited to the maximum index */
void IRAM_ATTR radio_gain(int gain)
{
	uint32_t r;

	if (gain > radio_max_gain())
		gain = radio_max_gain();
	r = (REG_READ(GAIN) & 0xffffff) | GAIN_MANUAL;
	/* Only a change takes effect, write a neighboring value first. */
	REG_WRITE(GAIN, r | (uint32_t)(gain ? gain - 1 : 1) << 24);
	esp_rom_delay_us(2);
	REG_WRITE(GAIN, r | (uint32_t)gain << 24);
}

/**
 * radio_tune() - configure the complete receiver
 * @pll_khz: PLL frequency, kHz
 * @divider: LO divider bit, see tuning.h
 * @gain: gain index, -1: AGC of the PHY
 */
void radio_tune(uint32_t pll_khz, bool divider, int gain)
{
	REG_CLR_BIT(GAIN, GAIN_MANUAL);
	lo_divider(false);
	chip_v7_set_chan(2412, 0); /* includes calibration */
	phy_set_freq(pll_khz / 1000, pll_khz % 1000);

	/* Disable the transmitter, enable the receiver. */
	ram_stop_tx_tone(1);
	pbus_workmode();
	rom_pbus_xpd_tx_off();
	ram_pbus_xpd_rx_on(1);
	set_rxclk_en(1);

	filter(48); /* approx. 15 MHz */
	if (gain >= 0)
		radio_gain(gain);
	lo_divider(divider);
	esp_rom_delay_us(3000);
}

/**
 * radio_wifi() - restore the configuration required by the 802.11 decoder
 *
 * Use radio_hop() to change the channel afterward.
 */
void radio_wifi(void)
{
	radio_tune(2440000, false, -1);
	for (int i = 0; i < 2; i++)
		rom_chip_i2c_writeReg(FILTER_BLOCK, ANALOG_HOST, FILTER_REG + i,
				      normal_filter[i]);
}

/**
 * radio_bank() - switch the capture unit to a bank
 * @bank: 0 or 1
 *
 * The position within the bank continues, it is not reset to 0.
 */
void IRAM_ATTR radio_bank(int bank)
{
	REG_WRITE(OWNER, (owner & ~0x10f00u) | 0x200u << bank);
	asm volatile("fence rw,rw" ::: "memory");
	/* The read ensures that the write has completed. */
	(void)REG_READ(OWNER);
}

/**
 * radio_start() - start continuous capture into a ring buffer
 * @bank: 0 or 1
 */
void IRAM_ATTR radio_start(int bank)
{
	REG_WRITE(CTRL, 0);
	REG_WRITE(SOURCE, SOURCE_IQ);
	REG_WRITE(CLOCK_A, 0xffffffff);
	REG_WRITE(CLOCK_C, 0x7ffff);
	REG_WRITE(CLOCK_B, 0xffffffff);
	/* Bits 15-18 are set to 15 as in esp-sdr, function unknown. */
	REG_WRITE(RADIO_POSITION,
		  (REG_READ(RADIO_POSITION) & ~0x78000u) | 15 << 15);
	/* Reset through bit 18, then start. */
	REG_WRITE(CTRL, CIRCULAR | radio_rate | 1 << 18);
	REG_WRITE(CTRL, CIRCULAR | radio_rate);
	radio_bank(bank);
	REG_WRITE(CTRL, CIRCULAR | radio_rate | RUN);
}

/* Stop the capture and return the banks to the CPU. */
void IRAM_ATTR radio_stop(void)
{
	REG_WRITE(CTRL, 0);
	REG_WRITE(OWNER, owner);
	asm volatile("fence rw,rw" ::: "memory");
}
