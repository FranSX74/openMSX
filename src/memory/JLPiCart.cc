#include "JLPiCart.hh"

#include "CommandController.hh"
#include "CommandException.hh"
#include "File.hh"
#include "FileContext.hh"
#include "Interpreter.hh"
#include "MSXCliComm.hh"
#include "MSXException.hh"
#include "serialize.hh"
#include "serialize_stl.hh"

#include "narrow.hh"
#include "one_of.hh"
#include "strCat.hh"

#include <algorithm>
#include <utility>

// What is emulated here, and where it comes from in the public firmware
// (github.com/MartinezTorres/jlpicart, commit 273177e). No firmware code is
// used: the repository has no licence, so the behaviour was re-implemented.
//
// - The slot is split in 8 pages of 8 kB. Each page shows one 8 kB segment
//   of the payload, or nothing (the cartridge then drives 00h on the bus).
// - The cartridge types and their bank switching follow fw/src/mappers,
//   including where they differ from the classic mappers (e.g. ROM_KONAMI
//   also switches on writes to 4000h-5FFFh).
// - Z80 stub (fw/src/z80stub): a small ROM at 4000h whose INIT routine
//   copies a trampoline to E000h, loads DE=7FFFh and HL=4030h and executes
//   JP (HL). From 4030h on the cartridge feeds the Z80 the instructions of
//   the active sequence; when there is none it returns JP (HL), so the Z80
//   spins at 4030h. A sequence ends by writing the result to 7FFFh
//   (LD (DE),A).
// - The firmware side of the stub and of the I/O ports is not fixed yet in
//   the firmware, so here it is scripted in Tcl.

namespace openmsx {

static constexpr unsigned SEG = 0x2000;
static constexpr size_t MAX_PAYLOAD = 16 * 1024 * 1024; // the flash size
static constexpr uint16_t STUB_EXEC = 0x4030;
static constexpr uint16_t STUB_OUT = 0x7FFF;
static constexpr uint8_t JP_HL = 0xE9;

// The stub ROM: the cartridge header and the code described above.
static constexpr std::array<uint8_t, 0x30> stubRom = {
	'A', 'B', 0x18, 0x40, 0, 0, 0, 0,  0, 0, 0, 0, 0, 0, 0, 0,
	// 4010h: trampoline (runs at E000h): wait until the cartridge at
	// 4000h has an INIT address, then jump to it
	0x2A, 0x02, 0x40, // LD HL,(4002h)
	0x7C,             // LD A,H
	0xB7,             // OR A
	0x28, 0xF9,       // JR Z,-7
	0xE9,             // JP (HL)
	// 4018h: INIT
	0xF3,             // DI
	0x11, 0x00, 0xE0, // LD DE,E000h
	0x21, 0x10, 0x40, // LD HL,4010h
	0x01, 0x08, 0x00, // LD BC,8
	0xED, 0xB0,       // LDIR
	0x11, 0xFF, 0x7F, // LD DE,7FFFh
	0x21, 0x30, 0x40, // LD HL,4030h
	0xE9,             // JP (HL)
	0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
};

struct CartInfo {
	std::string_view name;
	std::string_view description;
};
static constexpr std::array<CartInfo, size_t(JLPiCart::Cart::NUM)> cartInfo = {
	CartInfo{"Z80_STUB",         "Z80 stub (no payload)"},
	CartInfo{"ROM",              "plain ROM, 64 kB image starting at 0000h"},
	CartInfo{"ROM_32K_MIRRORED", "16/32 kB ROM at 4000h, mirrored"},
	CartInfo{"ROM_KONAMI",       "Konami mapper (8 kB)"},
	CartInfo{"ROM_KONAMI_Z",     "Konami mapper, switches only at 8000h-BFFFh"},
	CartInfo{"ROM_ASCII8",       "ASCII 8 kB mapper"},
	CartInfo{"ROM_ASCII16",      "ASCII 16 kB mapper"},
};

static JLPiCart::Cart parseCart(std::string_view s)
{
	for (auto i : xrange(cartInfo.size())) {
		if (cartInfo[i].name == s) return JLPiCart::Cart(i);
	}
	std::string msg = "Unknown cartridge type, must be one of:";
	for (const auto& c : cartInfo) strAppend(msg, ' ', c.name);
	throw CommandException(std::move(msg));
}

static std::string toHex(std::span<const uint8_t> data)
{
	static constexpr const char* digits = "0123456789abcdef";
	std::string s;
	for (auto b : data) {
		s += digits[b >> 4];
		s += digits[b & 15];
	}
	return s;
}
static std::vector<uint8_t> fromHex(std::string_view s)
{
	auto val = [](char c) { return (c <= '9') ? (c - '0') : (c - 'a' + 10); };
	std::vector<uint8_t> r;
	for (size_t i = 0; i + 1 < s.size(); i += 2) {
		r.push_back(narrow_cast<uint8_t>((val(s[i]) << 4) | val(s[i + 1])));
	}
	return r;
}


JLPiCart::JLPiCart(DeviceConfig& config)
	: MSXDevice(config)
	, cmd(getCommandController(), *this)
{
	initMapper();
}

JLPiCart::~JLPiCart() = default;

void JLPiCart::reset(EmuTime /*time*/)
{
	// The firmware rebuilds its cartridge on every reset of the MSX.
	stubQueue.clear();
	stubActive = false;
	bootPhase = 0;
	bootPayload.clear();
	initMapper();
}

void JLPiCart::initMapper()
{
	std::ranges::fill(segments, -1);
	switch (cart) {
	using enum Cart;
	case ROM:
		for (auto i : xrange(8)) setSegment(i, i);
		break;
	case ROM_32K_MIRRORED:
		for (auto i : xrange(8)) setSegment(i, (i + 2) % 4);
		break;
	case ROM_KONAMI:
	case ROM_KONAMI_Z:
		for (auto i : xrange(4)) setSegment(2 + i, i);
		break;
	case ROM_ASCII8:
		for (auto i : xrange(8)) setSegment(i, 0);
		break;
	case ROM_ASCII16:
		for (auto i : xrange(8)) setSegment(i, i % 2);
		break;
	default: // Z80_STUB: handled in stubRead()
		break;
	}
	invalidateDeviceRCache();
}

void JLPiCart::setSegment(unsigned page, unsigned segment)
{
	auto num = payload.size() / SEG;
	// The firmware does not check the range: it would read whatever
	// follows the image in the flash. Here the image is mirrored.
	segments[page] = num ? narrow<int32_t>(segment % num) : -1;
	invalidateDeviceRCache(page * SEG, SEG);
}

void JLPiCart::setCart(Cart type, std::vector<uint8_t> data, std::string name)
{
	cart = type;
	payload = std::move(data);
	payloadName = std::move(name);
	stubQueue.clear();
	stubActive = false;
	initMapper();
}

void JLPiCart::loadFile(const std::string& filename, std::vector<uint8_t>& out) const
{
	try {
		File file(userFileContext().resolve(filename));
		auto size = file.getSize();
		if (size == 0) throw CommandException("Empty file: ", filename);
		if (size > MAX_PAYLOAD) {
			throw CommandException("File is larger than the 16 MB flash: ", filename);
		}
		// pad to a multiple of 8 kB
		out.assign((size + SEG - 1) / SEG * SEG, 0xFF);
		file.read(std::span{out.data(), size});
	} catch (CommandException&) {
		throw;
	} catch (MSXException& e) {
		throw CommandException(e.getMessage());
	}
}

byte JLPiCart::stubRead(uint16_t address, bool peek)
{
	if (address < 0x4000 || address >= 0x6000) return 0x00;
	if (bootPhase == 2) {
		// The Z80 runs the trampoline at E000h and polls (4002h) for
		// an INIT address. Show "no cartridge" once, then hand over.
		if (!peek && address == 0x4003) {
			bootPhase = 0;
			setCart(bootCart, std::move(bootPayload), std::move(bootName));
			bootPayload.clear();
			bootName.clear();
		}
		return 0x00;
	}
	if (address < STUB_EXEC) return stubRom[address - 0x4000];
	// A queued sequence starts when the Z80 comes back to 4030h, so that
	// it is always executed from its first byte.
	if (!stubActive && !peek && address == STUB_EXEC && !stubQueue.empty()) {
		stubActive = true;
	}
	if (!stubActive) return JP_HL;
	const auto& code = stubQueue.front().code;
	auto idx = size_t(address - STUB_EXEC);
	return (idx < code.size()) ? code[idx] : JP_HL;
}

byte JLPiCart::readMem(uint16_t address, EmuTime /*time*/)
{
	if (cart == Cart::Z80_STUB) return stubRead(address, false);
	auto s = segments[address / SEG];
	return (s < 0) ? 0x00 : payload[size_t(s) * SEG + (address % SEG)];
}

byte JLPiCart::peekMem(uint16_t address, EmuTime /*time*/) const
{
	if (cart == Cart::Z80_STUB) {
		return const_cast<JLPiCart*>(this)->stubRead(address, true);
	}
	auto s = segments[address / SEG];
	return (s < 0) ? 0x00 : payload[size_t(s) * SEG + (address % SEG)];
}

const byte* JLPiCart::getReadCacheLine(uint16_t start) const
{
	if (cart == Cart::Z80_STUB) return nullptr;
	auto s = segments[start / SEG];
	if (s < 0) return nullptr;
	return &payload[size_t(s) * SEG + (start % SEG)];
}

byte* JLPiCart::getWriteCacheLine(uint16_t /*start*/)
{
	return nullptr;
}

void JLPiCart::writeMem(uint16_t address, byte value, EmuTime /*time*/)
{
	unsigned page = address / SEG;
	switch (cart) {
	using enum Cart;
	case Z80_STUB:
		if (address == STUB_OUT && stubActive) {
			stubActive = false;
			stubOutput = value;
			auto callback = std::move(stubQueue.front().callback);
			stubQueue.pop_front();
			if (bootPhase == 1 && stubQueue.empty()) {
				bootPhase = 2;
			}
			runCallback(std::move(callback), value);
		}
		break;
	case ROM_KONAMI:
		if (2 <= page && page < 6) setSegment(page, value);
		break;
	case ROM_KONAMI_Z:
		if (4 <= page && page < 6) setSegment(page, value);
		break;
	case ROM_ASCII8:
		if (page == 3) setSegment(2 + (address / 0x800) % 4, value);
		break;
	case ROM_ASCII16:
		if (page == 3) {
			unsigned p = 2 + 2 * ((address / 0x1000) % 2);
			setSegment(p + 0, 2 * value + 0);
			setSegment(p + 1, 2 * value + 1);
		}
		break;
	default:
		break;
	}
}

void JLPiCart::runCallback(TclObject callback, int value)
{
	if (callback.getString().empty()) return;
	try {
		callback.addListElement(value);
		callback.executeCommand(getCommandController().getInterpreter());
	} catch (MSXException& e) {
		getCliComm().printWarning(
			"Error in JLPiCart callback: ", e.getMessage());
	}
}

byte JLPiCart::readIO(uint16_t port, EmuTime /*time*/)
{
	if (ioReadCallback.getString().empty()) return 0xFF;
	try {
		TclObject command = ioReadCallback;
		command.addListElement(int(port & 0xFF));
		auto& interp = getCommandController().getInterpreter();
		return narrow_cast<byte>(command.executeCommand(interp).getInt(interp));
	} catch (MSXException& e) {
		getCliComm().printWarning(
			"Error in JLPiCart I/O read callback: ", e.getMessage());
		return 0xFF;
	}
}

byte JLPiCart::peekIO(uint16_t /*port*/, EmuTime /*time*/) const
{
	return 0xFF; // reading may have side effects in the script
}

void JLPiCart::writeIO(uint16_t port, byte value, EmuTime /*time*/)
{
	if (ioWriteCallback.getString().empty()) return;
	try {
		TclObject command = ioWriteCallback;
		command.addListElement(int(port & 0xFF));
		command.addListElement(int(value));
		command.executeCommand(getCommandController().getInterpreter());
	} catch (MSXException& e) {
		getCliComm().printWarning(
			"Error in JLPiCart I/O write callback: ", e.getMessage());
	}
}

void JLPiCart::queueStub(std::vector<uint8_t> code, const TclObject* callback)
{
	if (cart != Cart::Z80_STUB) {
		throw CommandException(
			"The Z80 stub is not the active cartridge "
			"(use 'jlpicart stub' and reset the MSX).");
	}
	if (bootPhase != 0) {
		throw CommandException("A 'jlpicart boot' is in progress.");
	}
	stubQueue.push_back(StubJob{std::move(code), callback ? *callback : TclObject()});
}


// class JLPiCart::Cmd

JLPiCart::Cmd::Cmd(CommandController& controller, JLPiCart& cart_)
	: Command(controller, "jlpicart")
	, cart(cart_)
{
}

void JLPiCart::Cmd::execute(std::span<const TclObject> tokens, TclObject& result)
{
	checkNumArgs(tokens, AtLeast{2}, "subcommand ?arg ...?");
	auto& interp = getInterpreter();
	auto sub = tokens[1].getString();
	auto n = tokens.size();
	auto byteArg = [&](size_t i) {
		return narrow_cast<uint8_t>(tokens[i].getInt(interp));
	};
	auto wordArg = [&](size_t i) {
		return narrow_cast<uint16_t>(tokens[i].getInt(interp));
	};
	// optional callback at position 'i'
	auto cb = [&](size_t i) -> const TclObject* {
		if (n > i + 1) throw SyntaxError();
		return (n == i + 1) ? &tokens[i] : nullptr;
	};
	auto need = [&](size_t count) {
		if (n < count) throw SyntaxError();
	};

	if (sub == "info") {
		result.addDictKeyValue("cartridge", cartInfo[size_t(cart.cart)].name);
		result.addDictKeyValue("payload", cart.payloadName);
		result.addDictKeyValue("size", int(cart.payload.size()));
		TclObject segs;
		for (auto s : cart.segments) segs.addListElement(int(s));
		result.addDictKeyValue("segments", segs);
		result.addDictKeyValue("stub_pending", int(cart.stubQueue.size()));
		result.addDictKeyValue("stub_result", int(cart.stubOutput));
	} else if (sub == "types") {
		for (const auto& c : cartInfo) {
			result.addListElement(c.name);
		}
	} else if (sub == one_of("load", "boot")) {
		checkNumArgs(tokens, 4, "file type");
		auto type = parseCart(tokens[3].getString());
		if (type == Cart::Z80_STUB) {
			throw CommandException("Use 'jlpicart stub' for the Z80 stub.");
		}
		std::vector<uint8_t> data;
		cart.loadFile(std::string(tokens[2].getString()), data);
		if (sub == "load") {
			// like the firmware does on a reset: swap right away
			cart.bootPhase = 0;
			cart.setCart(type, std::move(data), std::string(tokens[2].getString()));
		} else {
			// hand over from the running stub, through the trampoline
			cart.queueStub({0x21, 0x00, 0xE0, 0x12}, nullptr); // LD HL,E000h; LD (DE),A
			cart.bootPhase = 1;
			cart.bootCart = type;
			cart.bootPayload = std::move(data);
			cart.bootName = std::string(tokens[2].getString());
		}
	} else if (sub == "stub") {
		if (n == 2) {
			cart.bootPhase = 0;
			cart.setCart(Cart::Z80_STUB, {}, {});
			return;
		}
		auto op = tokens[2].getString();
		if (op == "readb") {
			need(4);
			auto a = wordArg(3);
			cart.queueStub({0x3A, uint8_t(a & 0xFF), uint8_t(a >> 8), 0x12}, cb(4));
		} else if (op == "writeb") {
			need(5);
			auto a = wordArg(3);
			cart.queueStub({0x3E, byteArg(4),
			                0x32, uint8_t(a & 0xFF), uint8_t(a >> 8), 0x12}, cb(5));
		} else if (op == "readio") {
			need(4);
			cart.queueStub({0xDB, byteArg(3), 0x12}, cb(4));
		} else if (op == "writeio") {
			need(5);
			cart.queueStub({0x3E, byteArg(4), 0xD3, byteArg(3), 0x12}, cb(5));
		} else if (op == "waitframe") {
			cart.queueStub({0xFB, 0x76, 0xF3, 0x12}, cb(3)); // EI; HALT; DI
		} else if (op == "trampoline") {
			cart.queueStub({0x21, 0x00, 0xE0, 0x12}, cb(3)); // LD HL,E000h
		} else if (op == "return") {
			cart.queueStub({0xE1, 0x12}, cb(3)); // POP HL
		} else if (op == "exec") {
			need(4);
			std::vector<uint8_t> code;
			auto len = tokens[3].getListLength(interp);
			if (len == 0) throw CommandException("Empty instruction list.");
			for (auto i : xrange(len)) {
				code.push_back(narrow_cast<uint8_t>(
					tokens[3].getListIndex(interp, i).getInt(interp)));
			}
			cart.queueStub(std::move(code), cb(4));
		} else if (op == "cancel") {
			cart.stubQueue.clear();
			cart.stubActive = false;
			cart.bootPhase = 0;
			cart.bootPayload.clear();
		} else if (op == "busy") {
			result = !cart.stubQueue.empty() || (cart.bootPhase != 0);
		} else if (op == "result") {
			result = int(cart.stubOutput);
		} else {
			throw CommandException(
				"Unknown stub operation '", op, "', must be one of: readb "
				"writeb readio writeio waitframe trampoline return exec "
				"cancel busy result");
		}
	} else if (sub == "io") {
		checkNumArgs(tokens, Between{3, 4}, "read|write ?proc?");
		auto dir = tokens[2].getString();
		if (dir != one_of("read", "write")) throw SyntaxError();
		auto& target = (dir == "read") ? cart.ioReadCallback : cart.ioWriteCallback;
		if (n == 4) {
			target = tokens[3];
		} else {
			result = target;
		}
	} else {
		throw CommandException(
			"Unknown subcommand '", sub,
			"', must be one of: info types load boot stub io");
	}
}

std::string JLPiCart::Cmd::help(std::span<const TclObject> /*tokens*/) const
{
	return "jlpicart info                        show the state of the cartridge\n"
	       "jlpicart types                       list the cartridge types\n"
	       "jlpicart load <file> <type>          put a ROM in the cartridge (then reset the MSX)\n"
	       "jlpicart boot <file> <type>          from the running Z80 stub, start a ROM\n"
	       "jlpicart stub                        make the Z80 stub the cartridge (then reset the MSX)\n"
	       "jlpicart stub readb <addr> ?proc?    let the Z80 read memory\n"
	       "jlpicart stub writeb <addr> <value> ?proc?\n"
	       "jlpicart stub readio <port> ?proc?   let the Z80 read an I/O port\n"
	       "jlpicart stub writeio <port> <value> ?proc?\n"
	       "jlpicart stub waitframe ?proc?       EI, HALT, DI\n"
	       "jlpicart stub trampoline ?proc?      jump to the trampoline at E000h\n"
	       "jlpicart stub return ?proc?          give control back to the BIOS\n"
	       "jlpicart stub exec <bytes> ?proc?    feed raw Z80 code; end it with LD (DE),A (0x12)\n"
	       "jlpicart stub busy|result|cancel     pending work, last result, drop the queue\n"
	       "jlpicart io read|write ?proc?        Tcl proc that answers the I/O ports of the cartridge\n"
	       "A stub operation is queued and runs while the Z80 waits in the stub;\n"
	       "<proc> is then called with the byte the Z80 wrote to 7FFFh.\n"
	       "The read proc gets the port and returns the value; the write proc gets port and value.\n";
}

void JLPiCart::Cmd::tabCompletion(std::vector<std::string>& tokens) const
{
	using namespace std::literals;
	if (tokens.size() == 2) {
		static constexpr std::array subs = {
			"info"sv, "types"sv, "load"sv, "boot"sv, "stub"sv, "io"sv,
		};
		completeString(tokens, subs);
	} else if (tokens.size() == 3 && tokens[1] == "stub") {
		static constexpr std::array ops = {
			"readb"sv, "writeb"sv, "readio"sv, "writeio"sv, "waitframe"sv,
			"trampoline"sv, "return"sv, "exec"sv, "cancel"sv, "busy"sv,
			"result"sv,
		};
		completeString(tokens, ops);
	} else if (tokens.size() == 3 && tokens[1] == "io") {
		static constexpr std::array dirs = {"read"sv, "write"sv};
		completeString(tokens, dirs);
	} else if (tokens.size() == 3 && tokens[1] == one_of("load", "boot")) {
		completeFileName(tokens, userFileContext());
	} else if (tokens.size() == 4 && tokens[1] == one_of("load", "boot")) {
		std::vector<std::string_view> names;
		for (const auto& c : cartInfo) names.push_back(c.name);
		completeString(tokens, names);
	}
}


template<typename Archive>
void JLPiCart::serialize(Archive& ar, unsigned /*version*/)
{
	ar.template serializeBase<MSXDevice>(*this);

	auto blob = [&](const char* sizeTag, const char* tag, std::vector<uint8_t>& v) {
		auto size = narrow<uint32_t>(v.size());
		ar.serialize(sizeTag, size);
		if constexpr (Archive::IS_LOADER) v.assign(size, 0);
		if (size) ar.serialize_blob(tag, std::span<uint8_t>{v});
	};

	auto type = std::to_underlying(cart);
	ar.serialize("cart", type);
	if constexpr (Archive::IS_LOADER) {
		cart = (type < std::to_underlying(Cart::NUM)) ? Cart(type) : Cart::Z80_STUB;
	}
	ar.serialize("payloadName", payloadName);
	blob("payloadSize", "payload", payload);
	ar.serialize("segments", segments,
	             "stubOutput", stubOutput,
	             "stubActive", stubActive,
	             "bootPhase", bootPhase);
	auto bootType = std::to_underlying(bootCart);
	ar.serialize("bootCart", bootType);
	if constexpr (Archive::IS_LOADER) {
		bootCart = (bootType < std::to_underlying(Cart::NUM)) ? Cart(bootType) : Cart::ROM;
	}
	ar.serialize("bootName", bootName);
	blob("bootPayloadSize", "bootPayload", bootPayload);

	std::vector<std::string> codes, callbacks;
	if constexpr (!Archive::IS_LOADER) {
		for (const auto& job : stubQueue) {
			codes.push_back(toHex(job.code));
			callbacks.emplace_back(job.callback.getString());
		}
	}
	ar.serialize("stubCodes", codes,
	             "stubCallbacks", callbacks);
	std::string ioRead(ioReadCallback.getString());
	std::string ioWrite(ioWriteCallback.getString());
	ar.serialize("ioRead", ioRead,
	             "ioWrite", ioWrite);
	if constexpr (Archive::IS_LOADER) {
		stubQueue.clear();
		for (auto i : xrange(std::min(codes.size(), callbacks.size()))) {
			stubQueue.push_back(StubJob{fromHex(codes[i]), TclObject(callbacks[i])});
		}
		if (stubQueue.empty()) stubActive = false;
		ioReadCallback = TclObject(ioRead);
		ioWriteCallback = TclObject(ioWrite);
		// keep the segments valid for the loaded payload
		auto num = narrow<int32_t>(payload.size() / SEG);
		for (auto& s : segments) {
			if (s >= num) s = -1;
		}
		invalidateDeviceRCache();
	}
}
INSTANTIATE_SERIALIZE_METHODS(JLPiCart);
REGISTER_MSXDEVICE(JLPiCart, "JLPiCart");

} // namespace openmsx
