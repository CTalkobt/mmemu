#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <functional>
#include <vector>
#include "device_info.h"
#include "deferred_options.h"

class IBus;
class ISignalLine;
class IBaSource;
class IPortDevice;
class IORegistry;

/**
 * Abstract base class for memory-mapped I/O devices.
 */
class IOHandler {
public:
    virtual ~IOHandler();

    // -----------------------------------------------------------------------
    // Configuration setters (overridden by concrete devices).
    // Defaults are no-ops so devices that don't need a setter can ignore it.
    // -----------------------------------------------------------------------
    virtual void setName    (const std::string&) {}
    virtual void setBaseAddr(uint32_t)           {}
    virtual void setClockHz (uint32_t)           {}
    virtual void setIrqLine (ISignalLine*)        {}
    virtual void setNmiLine (ISignalLine*)        {}

    // Port device attachment (VIA, CIA, PIA)
    virtual void setPortADevice(IPortDevice*) {}
    virtual void setPortBDevice(IPortDevice*) {}
    virtual IPortDevice* portADevice() const { return nullptr; }
    /** A port this device offers by name, for machine JSON "portWiring" (e.g. an IEEE-488 bus's "dataIn"). */
    virtual IPortDevice* namedPort(const std::string&) { return nullptr; }
    virtual IPortDevice* portBDevice() const { return nullptr; }
    /** Port bits set as outputs read the pin level, so a device can pull a
     *  line low that the chip drives high (the C64's joysticks on CIA1). */
    virtual void setOutputsReadPins(bool) {}

    // Port-A write callback — called with (pra, ddra) after each PRA/DDRA write.
    // CIA6526 overrides this for VIC-II bank switching.
    virtual void setPortAWriteCallback(std::function<void(uint8_t, uint8_t)>) {}
    /** Port-B write callback — called with (prb, ddrb) after each PRB/DDRB write
     *  (the C64's CIA1 PB4: the VIC-II's light pen line). */
    virtual void setPortBWriteCallback(std::function<void(uint8_t, uint8_t)>) {}
    /** The light pen input (a video chip): true while the line is low. */
    virtual void setLightPen(bool /*low*/) {}

    // Control-line attachment (VIA, PIA)
    virtual void setCA1Line(ISignalLine*) {}
    virtual void setCB1Line(ISignalLine*) {}
    virtual void setCA2Line(ISignalLine*) {}
    virtual void setCB2Line(ISignalLine*) {}

    // PIA-specific dual interrupt lines
    virtual void setIrqALine(ISignalLine*) {}
    virtual void setIrqBLine(ISignalLine*) {}

    // Named signal-line input (used by C64PLA for loram/hiram/charen)
    virtual void setSignalLine(const char*, ISignalLine*) {}

    // DMA / direct-read bus (VIC-II, ANTIC)
    virtual void setDmaBus(IBus*) {}

    // VIC banking base address
    virtual void setBankBase(uint32_t) {}

    // Color RAM pointer (VIC-I, VIC-II)
    virtual void setColorRam(const uint8_t*) {}

    // ROM data passthrough (video chips and banking controllers)
    virtual void setCharRom (const uint8_t*, uint32_t) {}
    virtual void setBasicRom(const uint8_t*, uint32_t) {}
    virtual void setKernalRom(const uint8_t*, uint32_t) {}
    virtual void setRamData  (const uint8_t*)           {}
    /**
     * The C64 expansion port: the cartridge's ROML ($8000) and ROMH ($A000,
     * or $E000 in Ultimax mode) images and its EXROM/GAME lines (true = the
     * cartridge pulls the line low). All null/false: no cartridge. The PLA
     * maps them; the VIC-II uses ROMH in Ultimax mode. True if the device
     * took them.
     */
    virtual bool setCartridgePort(const uint8_t* /*roml*/, uint32_t /*romlSize*/,
                                  const uint8_t* /*romh*/, uint32_t /*romhSize*/,
                                  bool /*exrom*/, bool /*game*/) { return false; }

    // Generic device-to-device link by role name (e.g. "crtc" → CRTC6545*).
    // Allows the JSON loader to wire companion devices without machine-specific casts.
    virtual void setLinkedDevice(const char*, IOHandler*) {}
    virtual ISignalLine* getSignalLine(const char*) { return nullptr; }
    virtual bool mountTape(const std::string& path) { return false; }
    virtual void controlTape(const std::string& op) {}
    virtual bool startTapeRecord()                           { return false; }
    virtual void stopTapeRecord()                            {}
    virtual bool saveTapeRecording(const std::string& path)  { return false; }
    virtual bool isTapeRecording() const                     { return false; }
    virtual bool isHaltRequested() const                     { return false; }
    /** A serial port's far end (CLI `serial`): e.g. "loopback", "tcp:PORT",
     *  "none". False if this device has no serial port or the spec fails. */
    virtual bool attachSerial(const std::string& /*spec*/)   { return false; }
    /** A command for a device's own host-side features, by name (the CLI
     *  `drivewire ...`: the CoCo's DriveWire server and its virtual channels).
     *  False if this device doesn't take `verb`; else `out` is the reply. */
    virtual bool deviceCommand(const std::string& /*verb*/, const std::vector<std::string>& /*args*/,
                               std::string& /*out*/) { return false; }
    /** A bus master (an REU's DMA): while it holds the bus, run one cycle of
     *  its work and return the cycles used (the CPU waits); 0 while it
     *  doesn't. Machines with a device that can take the bus call it before
     *  each CPU step (MachineDescriptor::busMasterStep). */
    virtual int busMasterCycle()                             { return 0; }
    /** The device pulling BA (the C64's VIC-II, #266): a bus master waits
     *  while it has the bus. */
    virtual void setBaSource(IBaSource* /*ba*/)              {}
    /** Cycle-exact access for a bus master (#304): called with the cycle
     *  (from 0) of busMasterCycle()'s access before it, so the machine can
     *  bring the other devices up to that cycle first. */
    virtual void setBusMasterSync(std::function<void(int)> /*sync*/) {}
    /** A setting for a device fitted at run time (an expansion's option:
     *  e.g. "size" = "512K", "image" = a path); false with `err` set if the
     *  device has no such option or the value doesn't fit. */
    virtual bool setOption(const std::string& /*key*/, const std::string& /*value*/, std::string& err) {
        err = "no such option";
        return false;
    }
    /** setOption now, or held until `when`: the device's startup has finished
     *  (OptionTiming::started: what that is, the device decides, e.g. the
     *  guest has sent its init codes) or a delay of guest time has passed
     *  (for a device the reset line doesn't reach). A device that can't tell
     *  takes only "now" (the default). */
    virtual bool setOptionWhen(const std::string& key, const std::string& value, const OptionTiming& when,
                               std::string& err) {
        if (when.kind == OptionTiming::Kind::Now) return setOption(key, value, err);
        err = std::string(name()) + " can't tell when its startup has finished: only now";
        return false;
    }
    /** The options setOptionWhen is holding. */
    virtual std::vector<PendingOption> pendingOptions() const { return {}; }

    /** Save the device's memory as an image file (an REU's RAM). */
    virtual bool saveDeviceImage(const std::string& /*path*/, std::string& err) {
        err = "this device has no image to save";
        return false;
    }

    // -----------------------------------------------------------------------
    // Identity (pure virtual — every device must provide these)
    // -----------------------------------------------------------------------

    /**
     * Unique name of the device (e.g. "VIC-II").
     */
    virtual const char* name() const = 0;

    /**
     * Base address where this device is mapped.
     */
    virtual uint32_t baseAddr() const = 0;

    /**
     * Address mask to determine the range handled by this device.
     */
    virtual uint32_t addrMask() const = 0;

    /**
     * Read from the device at the given address.
     * @return true if the address was handled by this device.
     */
    virtual bool ioRead(IBus* bus, uint32_t addr, uint8_t* val) = 0;

    /**
     * Read a register's value WITHOUT side effects, for debugger views, memory
     * dumps and the "before" value of a write: no flag cleared, no pointer or
     * queue advanced, no pending work done. The default is ioRead, for devices
     * whose reads change nothing; a device whose read changes state must
     * override it.
     * @return true if the address was handled by this device.
     */
    virtual bool ioPeek(IBus* bus, uint32_t addr, uint8_t* val) { return ioRead(bus, addr, val); }

    /**
     * Write to the device at the given address.
     * @return true if the address was handled by this device.
     */
    virtual bool ioWrite(IBus* bus, uint32_t addr, uint8_t val) = 0;

    /**
     * Reset the device to its power-on state.
     */
    virtual void reset() = 0;

    /**
     * Tick the device forward. Called each CPU step or cycle.
     */
    virtual void tick(uint64_t cycles) = 0;

    /**
     * Get detailed information about the device's current state.
     */
    virtual void getDeviceInfo(DeviceInfo& out) const {
        out.name = name();
        out.baseAddr = baseAddr();
        out.addrMask = addrMask();
    }

    /**
     * Return named computed values derived from internal device state.
     * These bypass I/O mapping and ROM overlays — they call device methods directly.
     * Used by the expression evaluator for "DEVICE.NAME" lookups (e.g. "VIC4.SCREEN").
     * Names should be uppercase, without the device prefix (caller prepends it).
     */
    virtual std::vector<std::pair<std::string, uint32_t>> getDerivedValues() const { return {}; }

    /** Short aliases for device name matching (e.g. "VIC4" for "VIC-IV"). */
    virtual std::vector<std::string> deviceAliases() const { return {}; }

    // Disk/Image management (optional overrides)
    virtual bool mountDisk(int unit, const std::string& path) { return false; }
    /** The unit a disk goes to when none is named (a CBM drive's device
     *  number, 8), or -1 for a device without one (#455). */
    virtual int defaultDiskUnit() const { return -1; }
    virtual void ejectDisk(int unit)                          {}
    virtual bool getDiskStatus(int unit, int& track, int& sector, bool& led) { return false; }
    virtual std::string getMountedDiskPath(int unit) { return ""; }

    /**
     * Lazy ticking (#490): true while the registry has taken this handler
     * off its tick list (setTickNeeded(false)). It still counts the cycles
     * the handler misses and ticks it with them all at once before any
     * read or write of it through the registry, or when it asks again. A
     * peek (dispatchPeek, maybe from another thread) doesn't catch it up.
     */
    bool tickParked() const { return m_tickParked; }
    /** The cycles a parked handler hasn't been ticked yet (0 unless parked):
     *  for a peek, which doesn't catch it up, to show what they'd change. */
    uint64_t ticksOwed() const;

protected:
    /**
     * Whether tick() has work to do (default: yes). A handler whose ticks
     * only count time, or do nothing until a register write or the host
     * starts something, says false while that holds and true when it
     * changes; tick() then runs again from the next tickAll(), first with
     * the cycles it missed. Its ticks must add up: tick(a) then tick(b)
     * must be the same as tick(a + b). Takes effect at the next tickAll();
     * safe to call from tick() itself or from another thread.
     */
    void setTickNeeded(bool on) {
        if (!on) m_tickWakeIn = 0;   // (parked until asked, not for a time)
        if (m_tickWanted.exchange(on, std::memory_order_relaxed) != on && m_tickDirty)
            m_tickDirty->store(true, std::memory_order_release);
    }

    /**
     * As setTickNeeded(false) until `cycles` more of its cycles have passed:
     * the tickAll() that reaches them ticks it again (first with what it
     * missed, then that tickAll's cycles), so an event due then (a timer
     * running out) lands in the same tickAll as if it had been ticked all
     * along. Being woken early does no harm.
     */
    void parkTicksFor(uint64_t cycles) {
        // Already parked (a catch-up's tick): its time stands, since a catch-up
        // brings no new event and an access that does wakes it anyway
        if (m_tickParked) return;
        m_tickWakeIn = cycles ? cycles : 1;
        m_tickWanted.store(false, std::memory_order_relaxed);
        if (m_tickDirty) m_tickDirty->store(true, std::memory_order_release);
    }

    /** While parked: take the missed cycles now, before state that counts
     *  them changes other than through the registry (a direct call). */
    void catchUpTicks();

private:
    friend class IORegistry;
    std::atomic<bool>  m_tickWanted{true};
    std::atomic<bool>* m_tickDirty = nullptr;   // the registry's, while registered
    IORegistry*        m_tickRegistry = nullptr;
    bool               m_tickParked = false;
    bool               m_tickByDevice = false;  // ticked with device cycles (setDeviceClocked)
    bool               m_tickNever = false;     // setUnticked: never ticked
    uint64_t           m_tickParkedAt = 0;      // the registry's clock it was ticked up to
    uint64_t           m_tickWakeIn = 0;        // parkTicksFor(), not yet applied (0: none)
    uint64_t           m_tickWakeAt = ~0ull;    // the registry's clock to unpark it at
};
