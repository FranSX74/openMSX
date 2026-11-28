#ifndef JLPICART_HH
#define JLPICART_HH

// FERPECT: high-level emulation of the JLPiCart (an MSX cartridge built
// around an RP2350B microcontroller, by Manuel Martinez Torres).
//
// The cartridge is a microcontroller running firmware, so what the MSX sees
// depends on the firmware. This device does not emulate the chip: it
// reproduces the MSX-visible behaviour of the public firmware (plain ROM and
// mapper cartridges, and the "Z80 stub") and leaves the firmware's own logic
// to Tcl scripts, through the 'jlpicart' command. See README_FERPECT.md, section 19.
// This is a FERPECT-only device: it is not meant to be proposed to the
// official openMSX.

#include "Command.hh"
#include "MSXDevice.hh"
#include "TclObject.hh"

#include <array>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace openmsx {

class JLPiCart final : public MSXDevice
{
public:
	// The cartridge types of the firmware (fw/src/mappers).
	enum class Cart : uint8_t {
		Z80_STUB, ROM, ROM_32K_MIRRORED, ROM_KONAMI, ROM_KONAMI_Z,
		ROM_ASCII8, ROM_ASCII16, NUM
	};

	explicit JLPiCart(DeviceConfig& config);
	~JLPiCart() override;

	void reset(EmuTime time) override;
	[[nodiscard]] byte readMem(uint16_t address, EmuTime time) override;
	[[nodiscard]] byte peekMem(uint16_t address, EmuTime time) const override;
	void writeMem(uint16_t address, byte value, EmuTime time) override;
	[[nodiscard]] const byte* getReadCacheLine(uint16_t start) const override;
	[[nodiscard]] byte* getWriteCacheLine(uint16_t start) override;
	[[nodiscard]] byte readIO(uint16_t port, EmuTime time) override;
	[[nodiscard]] byte peekIO(uint16_t port, EmuTime time) const override;
	void writeIO(uint16_t port, byte value, EmuTime time) override;

	template<typename Archive>
	void serialize(Archive& ar, unsigned version);

private:
	struct StubJob {
		std::vector<uint8_t> code;
		TclObject callback; // may be empty
	};

	void initMapper();
	void setCart(Cart type, std::vector<uint8_t> data, std::string name);
	void loadFile(const std::string& filename, std::vector<uint8_t>& out) const;
	void setSegment(unsigned page, unsigned segment);
	[[nodiscard]] byte stubRead(uint16_t address, bool peek);
	void runCallback(TclObject callback, int value);
	void queueStub(std::vector<uint8_t> code, const TclObject* callback);

	struct Cmd final : Command {
		Cmd(CommandController& controller, JLPiCart& cart);
		void execute(std::span<const TclObject> tokens, TclObject& result) override;
		[[nodiscard]] std::string help(std::span<const TclObject> tokens) const override;
		void tabCompletion(std::vector<std::string>& tokens) const override;
		JLPiCart& cart;
	} cmd;

	Cart cart = Cart::Z80_STUB;
	std::string payloadName;
	std::vector<uint8_t> payload;          // multiple of 8 kB
	std::array<int32_t, 8> segments = {};  // per 8 kB page, -1: reads as 00h

	// Z80 stub
	std::deque<StubJob> stubQueue; // front() is the active sequence
	bool stubActive = false; // the Z80 is executing front()
	uint8_t stubOutput = 0;

	// Hand-over from the stub to another cartridge ('jlpicart boot'):
	//  0: none, 1: waiting for the trampoline sequence to finish,
	//  2: the Z80 runs the trampoline in RAM, the slot reads as 00h.
	uint8_t bootPhase = 0;
	Cart bootCart = Cart::ROM;
	std::string bootName;
	std::vector<uint8_t> bootPayload;

	// I/O ports: handled by Tcl procs
	TclObject ioReadCallback;
	TclObject ioWriteCallback;
};

} // namespace openmsx

#endif
