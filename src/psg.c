#include "internal.h"

#include <string.h>

enum {
    CV_PSG_REGISTER_TONE_0 = 0,
    CV_PSG_REGISTER_TONE_1 = 2,
    CV_PSG_REGISTER_TONE_2 = 4,
    CV_PSG_REGISTER_NOISE = 6,
    CV_PSG_NOISE_LFSR_SEED = 0x4000,
    CV_PSG_NOISE_LFSR_MASK = 0x7FFF,
    CV_PSG_READY_BUSY_EDGES = 32,
    CV_PSG_TONE_DIVIDER_EDGES = 16,
    CV_PSG_CLOCK_HZ = CV_NTSC_CPU_CLOCK_HZ
};

static const int16_t cv_psg_gain_q12[16] = {
    4096, 3254, 2584, 2053, 1631, 1295, 1029, 817,
    649, 516, 410, 325, 258, 205, 163, 0
};

static bool cv_psg_is_tone_register(uint8_t reg) {
    return reg == CV_PSG_REGISTER_TONE_0 || reg == CV_PSG_REGISTER_TONE_1 ||
           reg == CV_PSG_REGISTER_TONE_2;
}

static unsigned int cv_psg_tone_index(uint8_t reg) {
    return (unsigned int)(reg / 2U);
}

static void cv_psg_reset_noise(cv_psg_state *psg) {
    psg->noise_lfsr = CV_PSG_NOISE_LFSR_SEED;
    psg->noise_elapsed = 0;
    psg->noise_output = 0;
}

static void cv_psg_shift_noise(cv_psg_state *psg) {
    const uint16_t old = psg->noise_lfsr;
    const uint16_t bit0 = (uint16_t)(old & UINT16_C(1));
    uint16_t feedback = bit0;

    psg->noise_output = (uint8_t)bit0;
    if ((psg->noise_control & UINT8_C(0x04)) != 0) {
        feedback ^= (uint16_t)((old >> 1) & UINT16_C(1));
    }
    psg->noise_lfsr = (uint16_t)(((old >> 1) | (feedback << 14)) &
                                 CV_PSG_NOISE_LFSR_MASK);
}

void cv_psg_reset(cv_machine *machine) {
    size_t index;
    if (machine == NULL) return;
    memset(&machine->psg, 0, sizeof(machine->psg));
    for (index = 0; index < 4; ++index) {
        machine->psg.attenuation[index] = UINT8_C(15);
    }
    cv_psg_reset_noise(&machine->psg);
}

bool cv_psg_busy(const cv_machine *machine) {
    return machine != NULL && machine->psg.ready_busy_edges != 0;
}

void cv_psg_write(cv_machine *machine, uint8_t value) {
    cv_psg_state *psg;
    uint8_t reg;

    if (machine == NULL) return;
    psg = &machine->psg;
    if ((value & UINT8_C(0x80)) != 0) {
        reg = (uint8_t)((value >> 4) & UINT8_C(0x07));
        psg->latched_register = reg;
        if (cv_psg_is_tone_register(reg)) {
            const unsigned int channel = cv_psg_tone_index(reg);
            psg->tone_period[channel] = (uint16_t)(
                (psg->tone_period[channel] & UINT16_C(0x03F0)) |
                (uint16_t)(value & UINT8_C(0x0F)));
        } else if (reg == CV_PSG_REGISTER_NOISE) {
            psg->noise_control = (uint8_t)(value & UINT8_C(0x07));
            cv_psg_reset_noise(psg);
        } else {
            psg->attenuation[(reg - 1U) / 2U] = (uint8_t)(value & UINT8_C(0x0F));
        }
    } else {
        reg = psg->latched_register;
        if (cv_psg_is_tone_register(reg)) {
            const unsigned int channel = cv_psg_tone_index(reg);
            psg->tone_period[channel] = (uint16_t)(
                (psg->tone_period[channel] & UINT16_C(0x000F)) |
                ((uint16_t)(value & UINT8_C(0x3F)) << 4));
        } else if (reg == CV_PSG_REGISTER_NOISE) {
            psg->noise_control = (uint8_t)(value & UINT8_C(0x07));
            cv_psg_reset_noise(psg);
        } else {
            psg->attenuation[(reg - 1U) / 2U] = (uint8_t)(value & UINT8_C(0x0F));
        }
    }
    psg->ready_busy_edges = CV_PSG_READY_BUSY_EDGES;
}

void cv_psg_advance_tick(cv_machine *machine) {
    cv_psg_state *psg;
    size_t channel;

    if (machine == NULL) return;
    psg = &machine->psg;
    if (psg->ready_busy_edges != 0) --psg->ready_busy_edges;

    ++psg->divider_phase;
    if (psg->divider_phase == CV_PSG_TONE_DIVIDER_EDGES) {
        psg->divider_phase = 0;
        for (channel = 0; channel < 3; ++channel) {
            const uint16_t period = psg->tone_period[channel] == 0
                                        ? UINT16_C(1024)
                                        : psg->tone_period[channel];
            ++psg->tone_elapsed[channel];
            if (psg->tone_elapsed[channel] >= period) {
                const uint8_t old_output = psg->tone_output[channel];
                psg->tone_elapsed[channel] = 0;
                psg->tone_output[channel] ^= UINT8_C(1);
                if (channel == 2 && old_output == 0 &&
                    psg->tone_output[channel] != 0 &&
                    (psg->noise_control & UINT8_C(0x03)) == UINT8_C(0x03)) {
                    cv_psg_shift_noise(psg);
                }
            }
        }
    }

    if ((psg->noise_control & UINT8_C(0x03)) != UINT8_C(0x03)) {
        static const uint16_t noise_periods[3] = {512, 1024, 2048};
        const uint16_t period = noise_periods[psg->noise_control & UINT8_C(0x03)];
        ++psg->noise_elapsed;
        if (psg->noise_elapsed >= period) {
            psg->noise_elapsed = 0;
            cv_psg_shift_noise(psg);
        }
    }
}

int16_t cv_psg_mix(const cv_machine *machine) {
    const cv_psg_state *psg;
    int32_t mixed = 0;
    size_t channel;

    if (machine == NULL) return 0;
    psg = &machine->psg;
    for (channel = 0; channel < 3; ++channel) {
        const int16_t gain = cv_psg_gain_q12[psg->attenuation[channel] & UINT8_C(0x0F)];
        mixed += psg->tone_output[channel] != 0 ? gain : -(int32_t)gain;
    }
    {
        const int16_t gain = cv_psg_gain_q12[psg->attenuation[3] & UINT8_C(0x0F)];
        mixed += psg->noise_output != 0 ? gain : -(int32_t)gain;
    }
    return (int16_t)mixed;
}
