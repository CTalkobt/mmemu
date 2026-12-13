#pragma once

#include "libdevices/main/io_handler.h"
#include "plugins/45gs02/main/cpu45gs02.h"
#include <functional>
#include <string>

/**
 * MEGA65 Hypervisor Virtualisation Control Registers ($D640-$D67F).
 *
 * In user mode: writes to $D640-$D67F trigger SYSCALL traps; reads give $00
 * (the registers are decoded only in hypervisor mode, gs4510.vhdl; a real
 * MEGA65 reads $D67D as $00 from a program).
 * In hypervisor mode: these are read/write registers for saved CPU state.
 * $D65D-$D66F: the virtual page registers of the flat 32-bit JMP/JSR/RTS
 * (Flat32State in the CPU).
 * $D67D, the hypervisor feature enables (gs4510.vhdl):
 *   bit 0 cartridge enable (reads 0), bit 1 JMP32EN, bit 2 ROMPROT
 *   (write-protect $20000-$3FFFF outside the hypervisor), bit 3 ASCFAST
 *   (stored: the VHDL wires it to nothing), bit 4 CPUFAST (the force_fast
 *   that POKE 0,65 also sets), bit 5 F4502 (stored: mmsim has no 6502
 *   personality), bit 6 written: hold IRQ/NMI off, and for 65535 clocks
 *   (~1.6 ms) after it is cleared; read: IEC bus active (0), bit 7 NMI
 *   pending (read/write).
 * Writing to $D67F (ENTEREXIT) exits hypervisor mode.
 *
 * Call intercepts: before HYPPO sees a user-mode trap, the machine's call
 * intercepts (libcore/main/intercept.h, from machines/mega65.json) may
 * service it, e.g. "mega65.hdos" for DOS calls from a host folder.
 */
class HypervisorRegs : public IOHandler {
public:
    explicit HypervisorRegs(MOS45GS02* cpu);
    ~HypervisorRegs() override = default;

    const char* name() const override { return "HypervisorRegs"; }
    uint32_t baseAddr() const override { return 0xD640; }
    uint32_t addrMask() const override { return 0x003F; } // 64 bytes

    void setName(const std::string& n) override { m_name = n; }
    void setBaseAddr(uint32_t) override {}

    bool ioRead(IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioWrite(IBus* bus, uint32_t addr, uint8_t val) override;
    void reset() override;
    void tick(uint64_t) override {}

    std::vector<std::string> deviceAliases() const override { return {"MEGA65_HYPERVISOR", "M45_HYPERVISOR"}; }

    /**
     * Called for each user-mode trap once the hypervisor is entered, with the
     * trap number (0-63) and the function: A & $7E for trap $00 (DOS, as
     * HYPPO dispatches it), else A. Return true if the call was serviced
     * (the hypervisor is left at once and HYPPO does not run).
     */
    using CallInterceptFn = std::function<bool(uint8_t trap, uint8_t function)>;
    void setCallIntercept(CallInterceptFn fn) { m_callIntercept = std::move(fn); }

    /** $D67D as last written in the hypervisor. */
    uint8_t features() const { return m_features; }
    /** $D67D.2 ROMPROT: writes to $20000-$3FFFF are dropped outside the hypervisor. */
    bool romWriteProtected() const { return (m_features & 0x04) != 0; }

    /** What $D67D reaches outside the CPU, and the device clock for its defer window. */
    struct FeatureHooks {
        std::function<bool()>     forceFast;     ///< force_fast now
        std::function<void(bool)> setForceFast;  ///< bit 4 written
        std::function<uint64_t()> now;           ///< the 40.5 MHz clock, in cycles
    };
    void setFeatureHooks(FeatureHooks hooks) { m_hooks = std::move(hooks); }

    /** IRQ/NMI held off by $D67D bit 6 (irq_defer_active). */
    bool interruptsDeferred() const;

    /**
     * GeoRAM's block ($DFFF, offset $FF) or page ($DFFE, offset $FE) register,
     * written. gs4510.vhdl latches them when the write's long address is
     * $FFDxFFF/$FFDxFFE; the machine decides when that is.
     */
    void georamWrite(uint8_t offset, uint8_t val);
    /**
     * georam_page (20 bits, x 256 bytes): the $D670 base's bits 19..14, then
     * (block & mask) << 6 | page, rebuilt every clock. The core computes it
     * but never uses it: the $DExx window's remap is overwritten.
     */
    uint32_t georamPage() const;

    /** irq_defer_counter: 65535 clocks of 40.5 MHz. */
    static constexpr uint64_t DEFER_CLOCKS = 65535;

private:
    // gs4510.vhdl power-on values: flat32_enabled = '1', rom_writeprotect =
    // '0', speed_gate_enable_internal = '1', force_4502 = '1'
    static constexpr uint8_t FEATURES_RESET = 0x2A;
    FeatureHooks m_hooks;
    bool     m_deferRequest = false;   // irq_defer_request ($D67D bit 6 written 1)
    bool     m_deferHeld = false;      // irq_defer_active while the request is held
    uint64_t m_deferUntil = 0;         // phi cycle the window ends

    // GeoRAM (gs4510.vhdl): power-on values only, not reset by a CPU reset
    uint8_t m_georamBase = 0x00;       // $D670 (georam_page bits 19..12)
    uint8_t m_georamMask = 128 / 16;   // $D671, 16 KB blocks
    uint8_t m_georamBlock = 0;         // $DFFF
    uint8_t m_georamBlockPage = 0;     // $DFFE

    MOS45GS02* m_cpu;
    uint8_t m_features = FEATURES_RESET;
    std::string m_name = "HypervisorRegs";
    CallInterceptFn m_callIntercept;
};
