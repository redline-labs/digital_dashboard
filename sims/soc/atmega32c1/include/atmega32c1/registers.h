// The ATmega32C1's I/O registers by data address, their bits, and its interrupt vectors (data sheet, "Register Summary"
// and "Interrupt Vectors in ATmega16/32/64/M1/C1").
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace sim::atmega32c1 {

namespace reg {
inline constexpr uint16_t PINB = 0x23, DDRB = 0x24, PORTB = 0x25, PINC = 0x26, DDRC = 0x27, PORTC = 0x28, PIND = 0x29,
                          DDRD = 0x2A, PORTD = 0x2B, PINE = 0x2C, DDRE = 0x2D, PORTE = 0x2E;
inline constexpr uint16_t TIFR0 = 0x35, TIFR1 = 0x36, GPIOR1 = 0x39, GPIOR2 = 0x3A, PCIFR = 0x3B, EIFR = 0x3C,
                          EIMSK = 0x3D, GPIOR0 = 0x3E, EECR = 0x3F, EEDR = 0x40, EEARL = 0x41, EEARH = 0x42,
                          GTCCR = 0x43, TCCR0A = 0x44, TCCR0B = 0x45, TCNT0 = 0x46, OCR0A = 0x47, OCR0B = 0x48,
                          PLLCSR = 0x49, SPCR = 0x4C, SPSR = 0x4D, SPDR = 0x4E, ACSR = 0x50, SMCR = 0x53,
                          MCUSR = 0x54, MCUCR = 0x55, SPMCSR = 0x57, WDTCSR = 0x60, CLKPR = 0x61, PRR = 0x64,
                          OSCCAL = 0x66, PCICR = 0x68, EICRA = 0x69, PCMSK0 = 0x6A, PCMSK1 = 0x6B, PCMSK2 = 0x6C,
                          PCMSK3 = 0x6D, TIMSK0 = 0x6E, TIMSK1 = 0x6F, ADCSRA = 0x7A, TCCR1A = 0x80, TCCR1B = 0x81,
                          TCCR1C = 0x82, TCNT1L = 0x84, TCNT1H = 0x85, ICR1L = 0x86, ICR1H = 0x87, OCR1AL = 0x88,
                          OCR1AH = 0x89, OCR1BL = 0x8A, OCR1BH = 0x8B;
inline constexpr uint16_t CANGCON = 0xD8, CANGSTA = 0xD9, CANGIT = 0xDA, CANGIE = 0xDB, CANEN2 = 0xDC, CANEN1 = 0xDD,
                          CANIE2 = 0xDE, CANIE1 = 0xDF, CANSIT2 = 0xE0, CANSIT1 = 0xE1, CANBT1 = 0xE2, CANBT2 = 0xE3,
                          CANBT3 = 0xE4, CANTCON = 0xE5, CANTIML = 0xE6, CANTIMH = 0xE7, CANTTCL = 0xE8,
                          CANTTCH = 0xE9, CANTEC = 0xEA, CANREC = 0xEB, CANHPMOB = 0xEC, CANPAGE = 0xED,
                          CANSTMOB = 0xEE, CANCDMOB = 0xEF, CANIDT4 = 0xF0, CANIDT1 = 0xF3, CANIDM4 = 0xF4,
                          CANIDM1 = 0xF7, CANSTML = 0xF8, CANSTMH = 0xF9, CANMSG = 0xFA;
}  // namespace reg

namespace vector {
inline constexpr unsigned kT1Capture = 11, kT1CompareA = 12, kT1CompareB = 13, kT1Overflow = 14, kT0CompareA = 15,
                          kT0CompareB = 16, kT0Overflow = 17, kCan = 18, kCanTimerOverrun = 19, kWatchdog = 28,
                          kEepromReady = 29;
inline constexpr unsigned kCount = 31;
}  // namespace vector

struct NamedRegister {
    std::string_view name;
    uint16_t address;
    uint8_t bytes = 1;
};

// What a debugger lists and reads by name.
inline constexpr NamedRegister kRegisterNames[] = {
    {"PINB", reg::PINB},       {"DDRB", reg::DDRB},       {"PORTB", reg::PORTB},     {"PINC", reg::PINC},
    {"DDRC", reg::DDRC},       {"PORTC", reg::PORTC},     {"PIND", reg::PIND},       {"DDRD", reg::DDRD},
    {"PORTD", reg::PORTD},     {"PINE", reg::PINE},       {"DDRE", reg::DDRE},       {"PORTE", reg::PORTE},
    {"TIFR0", reg::TIFR0},     {"TIFR1", reg::TIFR1},     {"EECR", reg::EECR},       {"EEDR", reg::EEDR},
    {"EEAR", reg::EEARL, 2},   {"TCCR0A", reg::TCCR0A},   {"TCCR0B", reg::TCCR0B},   {"TCNT0", reg::TCNT0},
    {"OCR0A", reg::OCR0A},     {"OCR0B", reg::OCR0B},     {"SMCR", reg::SMCR},       {"MCUSR", reg::MCUSR},
    {"MCUCR", reg::MCUCR},     {"SPMCSR", reg::SPMCSR},   {"WDTCSR", reg::WDTCSR},   {"CLKPR", reg::CLKPR},
    {"TIMSK0", reg::TIMSK0},   {"TIMSK1", reg::TIMSK1},   {"TCCR1A", reg::TCCR1A},   {"TCCR1B", reg::TCCR1B},
    {"TCNT1", reg::TCNT1L, 2}, {"ICR1", reg::ICR1L, 2},   {"OCR1A", reg::OCR1AL, 2}, {"OCR1B", reg::OCR1BL, 2},
    {"CANGCON", reg::CANGCON}, {"CANGSTA", reg::CANGSTA}, {"CANGIT", reg::CANGIT},   {"CANGIE", reg::CANGIE},
    {"CANEN2", reg::CANEN2},   {"CANIE2", reg::CANIE2},   {"CANSIT2", reg::CANSIT2}, {"CANBT1", reg::CANBT1},
    {"CANBT2", reg::CANBT2},   {"CANBT3", reg::CANBT3},   {"CANTCON", reg::CANTCON}, {"CANTIM", reg::CANTIML, 2},
    {"CANTEC", reg::CANTEC},   {"CANREC", reg::CANREC},   {"CANHPMOB", reg::CANHPMOB}, {"CANPAGE", reg::CANPAGE},
    {"CANSTMOB", reg::CANSTMOB}, {"CANCDMOB", reg::CANCDMOB},
};

// {name, count} of the vectors, by number.
inline constexpr std::array<std::string_view, vector::kCount> kVectorNames = {
    "RESET",       "ANACOMP0",    "ANACOMP1",    "ANACOMP2", "ANACOMP3",    "PSC_FAULT",   "PSC_EC",   "INT0",
    "INT1",        "INT2",        "INT3",        "TIMER1_CAPT", "TIMER1_COMPA", "TIMER1_COMPB", "TIMER1_OVF", "TIMER0_COMPA",
    "TIMER0_COMPB", "TIMER0_OVF", "CAN_INT",     "CAN_TOVF", "LIN_TC",      "LIN_ERR",     "PCINT0",   "PCINT1",
    "PCINT2",      "PCINT3",      "SPI_STC",     "ADC",      "WDT",         "EE_READY",    "SPM_READY"};

}  // namespace sim::atmega32c1
