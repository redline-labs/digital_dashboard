// The MC9S12P32's registers by their names in the S12P-Family Reference Manual (appendix D, "Detailed Register Address
// Map"), for the decompiler. A pair of registers that the CPU can access as a word is one, without the H and L.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>

namespace sim::mc9s12p {

struct NamedRegister {
    std::string_view name;
    uint16_t address;
    uint8_t bytes = 1;
};

inline constexpr auto kRegisterNames = std::to_array<NamedRegister>({
    {"PORTA", 0x000}, {"PORTB", 0x001}, {"DDRA", 0x002}, {"DDRB", 0x003}, {"PORTE", 0x008}, {"DDRE", 0x009}, {"MODE", 0x00B},
    {"PUCR", 0x00C}, {"RDRIV", 0x00D}, {"DIRECT", 0x011}, {"PPAGE", 0x015}, {"PARTID", 0x01A, 2}, {"ECLKCTL", 0x01C},
    {"IRQCR", 0x01E}, {"DBGC1", 0x020}, {"DBGSR", 0x021}, {"DBGTCR", 0x022}, {"DBGC2", 0x023}, {"DBGTB", 0x024, 2},
    {"DBGCNT", 0x026}, {"DBGSCRX", 0x027}, {"DBGXCTL", 0x028}, {"DBGXAH", 0x029}, {"DBGXAM", 0x02A}, {"DBGXAL", 0x02B},
    {"DBGADH", 0x02C}, {"DBGADL", 0x02D}, {"DBGADHM", 0x02E}, {"DBGADLM", 0x02F}, {"CPMUSYNR", 0x034}, {"CPMUREFDIV", 0x035},
    {"CPMUPOSTDIV", 0x036}, {"CPMUFLG", 0x037}, {"CPMUINT", 0x038}, {"CPMUCLKS", 0x039}, {"CPMUPLL", 0x03A},
    {"CPMURTI", 0x03B}, {"CPMUCOP", 0x03C}, {"CPMUARMCOP", 0x03F}, {"TIOS", 0x040}, {"CFORC", 0x041}, {"OC7M", 0x042},
    {"OC7D", 0x043}, {"TCNT", 0x044, 2}, {"TSCR1", 0x046}, {"TTOV", 0x047}, {"TCTL1", 0x048}, {"TCTL2", 0x049},
    {"TCTL3", 0x04A}, {"TCTL4", 0x04B}, {"TIE", 0x04C}, {"TSCR2", 0x04D}, {"TFLG1", 0x04E}, {"TFLG2", 0x04F},
    {"TC0", 0x050, 2}, {"TC1", 0x052, 2}, {"TC2", 0x054, 2}, {"TC3", 0x056, 2}, {"TC4", 0x058, 2}, {"TC5", 0x05A, 2},
    {"TC6", 0x05C, 2}, {"TC7", 0x05E, 2}, {"PACTL", 0x060}, {"PAFLG", 0x061}, {"PACNT", 0x062, 2}, {"OCPD", 0x06C},
    {"PTPSR", 0x06E}, {"ATDCTL0", 0x070}, {"ATDCTL1", 0x071}, {"ATDCTL2", 0x072}, {"ATDCTL3", 0x073}, {"ATDCTL4", 0x074},
    {"ATDCTL5", 0x075}, {"ATDSTAT0", 0x076}, {"ATDCMPE", 0x078, 2}, {"ATDSTAT2", 0x07A, 2}, {"ATDDIEN", 0x07C, 2},
    {"ATDCMPHT", 0x07E, 2}, {"ATDDR0", 0x080, 2}, {"ATDDR1", 0x082, 2}, {"ATDDR2", 0x084, 2}, {"ATDDR3", 0x086, 2},
    {"ATDDR4", 0x088, 2}, {"ATDDR5", 0x08A, 2}, {"ATDDR6", 0x08C, 2}, {"ATDDR7", 0x08E, 2}, {"ATDDR8", 0x090, 2},
    {"ATDDR9", 0x092, 2}, {"PWME", 0x0A0}, {"PWMPOL", 0x0A1}, {"PWMCLK", 0x0A2}, {"PWMPRCLK", 0x0A3}, {"PWMCAE", 0x0A4},
    {"PWMCTL", 0x0A5}, {"PWMSCLA", 0x0A8}, {"PWMSCLB", 0x0A9}, {"PWMCNT0", 0x0AC}, {"PWMCNT1", 0x0AD}, {"PWMCNT2", 0x0AE},
    {"PWMCNT3", 0x0AF}, {"PWMCNT4", 0x0B0}, {"PWMCNT5", 0x0B1}, {"PWMPER0", 0x0B2}, {"PWMPER1", 0x0B3}, {"PWMPER2", 0x0B4},
    {"PWMPER3", 0x0B5}, {"PWMPER4", 0x0B6}, {"PWMPER5", 0x0B7}, {"PWMDTY0", 0x0B8}, {"PWMDTY1", 0x0B9}, {"PWMDTY2", 0x0BA},
    {"PWMDTY3", 0x0BB}, {"PWMDTY4", 0x0BC}, {"PWMDTY5", 0x0BD}, {"PWMSDN", 0x0BE}, {"SCIBD", 0x0C8, 2}, {"SCICR1", 0x0CA},
    {"SCICR2", 0x0CB}, {"SCISR1", 0x0CC}, {"SCISR2", 0x0CD}, {"SCIDRH", 0x0CE}, {"SCIDRL", 0x0CF}, {"SPICR1", 0x0D8},
    {"SPICR2", 0x0D9}, {"SPIBR", 0x0DA}, {"SPISR", 0x0DB}, {"SPIDR", 0x0DC, 2}, {"FCLKDIV", 0x100}, {"FSEC", 0x101},
    {"FCCOBIX", 0x102}, {"FCNFG", 0x104}, {"FERCNFG", 0x105}, {"FSTAT", 0x106}, {"FERSTAT", 0x107}, {"FPROT", 0x108},
    {"DFPROT", 0x109}, {"FCCOB", 0x10A, 2}, {"FOPT", 0x110}, {"IVBR", 0x120}, {"CAN0CTL0", 0x140}, {"CAN0CTL1", 0x141},
    {"CAN0BTR0", 0x142}, {"CAN0BTR1", 0x143}, {"CAN0RFLG", 0x144}, {"CAN0RIER", 0x145}, {"CAN0TFLG", 0x146},
    {"CAN0TIER", 0x147}, {"CAN0TARQ", 0x148}, {"CAN0TAAK", 0x149}, {"CAN0TBSEL", 0x14A}, {"CAN0IDAC", 0x14B},
    {"CAN0MISC", 0x14D}, {"CAN0RXERR", 0x14E}, {"CAN0TXERR", 0x14F}, {"CAN0IDAR0", 0x150}, {"CAN0IDAR1", 0x151},
    {"CAN0IDAR2", 0x152}, {"CAN0IDAR3", 0x153}, {"CAN0IDMR0", 0x154}, {"CAN0IDMR1", 0x155}, {"CAN0IDMR2", 0x156},
    {"CAN0IDMR3", 0x157}, {"CAN0IDAR4", 0x158}, {"CAN0IDAR5", 0x159}, {"CAN0IDAR6", 0x15A}, {"CAN0IDAR7", 0x15B},
    {"CAN0IDMR4", 0x15C}, {"CAN0IDMR5", 0x15D}, {"CAN0IDMR6", 0x15E}, {"CAN0IDMR7", 0x15F}, {"CAN0RXIDR0", 0x160},
    {"CAN0RXIDR1", 0x161}, {"CAN0RXIDR2", 0x162}, {"CAN0RXIDR3", 0x163}, {"CAN0RXDSR0", 0x164}, {"CAN0RXDSR1", 0x165},
    {"CAN0RXDSR2", 0x166}, {"CAN0RXDSR3", 0x167}, {"CAN0RXDSR4", 0x168}, {"CAN0RXDSR5", 0x169}, {"CAN0RXDSR6", 0x16A},
    {"CAN0RXDSR7", 0x16B}, {"CAN0RXDLR", 0x16C}, {"CAN0RXTSR", 0x16E, 2}, {"CAN0TXIDR0", 0x170}, {"CAN0TXIDR1", 0x171},
    {"CAN0TXIDR2", 0x172}, {"CAN0TXIDR3", 0x173}, {"CAN0TXDSR0", 0x174}, {"CAN0TXDSR1", 0x175}, {"CAN0TXDSR2", 0x176},
    {"CAN0TXDSR3", 0x177}, {"CAN0TXDSR4", 0x178}, {"CAN0TXDSR5", 0x179}, {"CAN0TXDSR6", 0x17A}, {"CAN0TXDSR7", 0x17B},
    {"CAN0TXDLR", 0x17C}, {"CAN0TXTBPR", 0x17D}, {"CAN0TXTSR", 0x17E, 2}, {"PTT", 0x240}, {"PTIT", 0x241}, {"DDRT", 0x242},
    {"RDRT", 0x243}, {"PERT", 0x244}, {"PPST", 0x245}, {"PTTRR", 0x247}, {"PTS", 0x248}, {"PTIS", 0x249}, {"DDRS", 0x24A},
    {"RDRS", 0x24B}, {"PERS", 0x24C}, {"PPSS", 0x24D}, {"WOMS", 0x24E}, {"PTM", 0x250}, {"PTIM", 0x251}, {"DDRM", 0x252},
    {"RDRM", 0x253}, {"PERM", 0x254}, {"PPSM", 0x255}, {"WOMM", 0x256}, {"MODRR", 0x257}, {"PTP", 0x258}, {"PTIP", 0x259},
    {"DDRP", 0x25A}, {"RDRP", 0x25B}, {"PERP", 0x25C}, {"PPSP", 0x25D}, {"PIEP", 0x25E}, {"PIFP", 0x25F}, {"PTJ", 0x268},
    {"PTIJ", 0x269}, {"DDRJ", 0x26A}, {"RDRJ", 0x26B}, {"PERJ", 0x26C}, {"PPSJ", 0x26D}, {"PIEJ", 0x26E}, {"PIFJ", 0x26F},
    {"PT0AD0", 0x270}, {"PT1AD0", 0x271}, {"DDR0AD0", 0x272}, {"DDR1AD0", 0x273}, {"RDR0AD0", 0x274}, {"RDR1AD0", 0x275},
    {"PER0AD0", 0x276}, {"PER1AD0", 0x277}, {"CPMUHTCTL", 0x2F0}, {"CPMULVCTL", 0x2F1}, {"CPMUAPICTL", 0x2F2},
    {"CPMUAPITR", 0x2F3}, {"CPMUAPIR", 0x2F4, 2}, {"CPMUHTTR", 0x2F7}, {"CPMUIRCTRIM", 0x2F8, 2}, {"CPMUOSC", 0x2FA},
    {"CPMUPROT", 0x2FB},
});
static_assert(std::ranges::adjacent_find(kRegisterNames, [](const NamedRegister& a, const NamedRegister& b) {
                  return a.address + a.bytes > b.address;
              }) == kRegisterNames.end(),
              "not in order, or one lies in another");
static_assert(kRegisterNames.back().address < 0x400);

}  // namespace sim::mc9s12p
