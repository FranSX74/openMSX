// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Alex Moncks
// Engine timing after Hesoten's blueMSX+ geo3d device (Geo3DDevice.c).

#include "Geo3D.hh"

#include "DisplayMode.hh"
#include "MSXException.hh"
#include "MSXMotherBoard.hh"
#include "VDP.hh"
#include "VDPCmdEngine.hh"
#include "serialize.hh"
#include "serialize_stl.hh"

#include <algorithm>

namespace openmsx {

// One engine clock of geo3d: 2 per 21.477 MHz tick.
static constexpr auto EC = EmuDuration::hz(3579545 * 12);
// How often a busy command engine is checked: 16 ticks of 21.477 MHz. The
// end time of a command is exact whenever it is seen, so this only bounds
// the host work.
static constexpr auto POLL = EmuDuration::hz(3579545 * 6) * 16;

static EmuTime later(EmuTime a, EmuTime b) { return std::max(a, b); }

// ec from 'from' to 'to', 0 when 'to' is earlier
static uint32_t ecSince(EmuTime from, EmuTime to)
{
	return (to > from) ? uint32_t((to - from) / EC) : 0;
}

Geo3D::Geo3D(const DeviceConfig& config)
	: MSXDevice(config)
	, Schedulable(getMotherBoard().getScheduler())
	, vdpName(config.getChildData("vdp", "VDP"))
{
}

void Geo3D::init()
{
	MSXDevice::init();
	vdp = dynamic_cast<VDP*>(getMotherBoard().findDevice(vdpName));
	if (!vdp) {
		throw MSXException("Geo3D: no VDP named \"", vdpName, "\" in this machine.");
	}
}

void Geo3D::reset(EmuTime /*time*/)
{
	removeSyncPoint();
	core.reset();
	phase = PH_IDLE;
}

bool Geo3D::vdpBusy(EmuTime time) const
{
	return (vdp->getCmdEngine().peekStatus2(time) & VDPCmdEngine::CE) != 0;
}

// P of the next command: the holding register takes it once the last one is
// written, and never earlier than the producer, unstalled, gets to it.
EmuTime Geo3D::pendingReady(uint32_t readyEc) const
{
	if (issued == 0) return runTime + EC * readyEc;
	return later(ready + EC * (readyEc - lastReady), issueEnd + EC);
}

// When the producer reaches R_DRAIN, known once at most one command is left
// for it to hand over.
bool Geo3D::producerEnd(EmuTime& end) const
{
	uint32_t drain = core.endClock();
	switch (core.commandsLeft()) {
	case 0:
		end = (issued == 0) ? runTime + EC * drain
		                    : ready + EC * (drain - lastReady);
		return true;
	case 1: {
		uint32_t readyEc = core.peekCommand().ready;
		end = pendingReady(readyEc) + EC * (drain - readyEc);
		return true;
	}
	default:
		return false;
	}
}

// The engine clock since RUN and the producer's end on the same scale, for
// the status bits.
void Geo3D::statusClock(EmuTime time, uint32_t& ec, uint32_t& edgeEnd) const
{
	ec = UINT32_MAX;
	edgeEnd = 0;
	if (!core.isRunning()) return;
	ec = ecSince(runTime, time);
	edgeEnd = UINT32_MAX;
	if (EmuTime end = EmuTime::zero(); producerEnd(end)) {
		edgeEnd = ecSince(runTime, end);
	}
}

// The issuer starts once the VDP's CE, synced over a clock, reads 0 and 4
// clocks have passed since the last write; R#46 lands one clock after its
// turn, so 14 ec after CE falls for LINE and 22 for LRMM.
void Geo3D::plan()
{
	if (!core.hasCommand()) {
		(void)producerEnd(due); // always known with no command left
		if (issued != 0) {
			// RUN busy drops 1.5 ec after the last CE fall at the earliest.
			due = later(due, ceFall + EC * 3 / 2);
		}
		phase = PH_DRAIN;
		return;
	}
	const auto& c = core.peekCommand();
	nextReady = pendingReady(c.ready);
	EmuTime start = later(nextReady + EC, ceFall + EC * 2);
	if (issued != 0) {
		start = later(start, issueEnd + EC * 5);
	}
	nextEnd = start + EC * c.size;
	due = nextEnd + EC;
	phase = PH_LAND;
}

// Writes the command due now.
void Geo3D::issue(EmuTime time)
{
	uint32_t readyEc = core.peekCommand().ready;
	auto c = core.nextCommand(); // copy: a fill row may be rewritten below

	// A one-row face fill (LINE, IMP, to the right, in SCREEN 8) is run by
	// the V9968 as HMMV: the same pixels, written a byte at a time.
	if (faces && !c.isLrmm() && c.bytes[10] == 0x70 && (c.bytes[9] & 0x0D) == 0 &&
	    c.bytes[6] == 0 && c.bytes[7] == 0 &&
	    (c.bytes[0] | (c.bytes[1] << 8)) < 256 &&
	    vdp->getDisplayMode().getBase() == DisplayMode::GRAPHIC7) {
		unsigned nx = (c.bytes[4] | (c.bytes[5] << 8)) + 1;
		c.bytes[4] = uint8_t(nx & 0xFF);
		c.bytes[5] = uint8_t(nx >> 8);
		c.bytes[6] = 1; // NY
		c.bytes[10] = 0xC0; // HMMV
	}
	for (unsigned k = 0; k < c.size; ++k) {
		vdp->changeRegister(uint8_t(c.regNum(k)), c.bytes[k], time);
	}

	++issued;
	lastReady = readyEc;
	ready = nextReady;
	issueEnd = nextEnd;
	phase = PH_WAIT_CE;
}

void Geo3D::pump(EmuTime time)
{
	removeSyncPoint();
	auto& engine = vdp->getCmdEngine();
	while (true) {
		switch (phase) {
		case PH_START:
			// A RUN with nothing to draw does not wait on the VDP.
			if (core.hasCommand() && vdpBusy(time)) {
				phase = PH_WAIT_CE;
				break;
			}
			ceFall = runTime - EC * 2;
			endSeen = engine.getLastCommandEnd();
			plan();
			break;
		case PH_WAIT_CE:
			if (vdpBusy(time)) {
				setSyncPoint(time + POLL);
				return;
			}
			// Read only after the engine was seen busy, so it is never stale.
			ceFall = engine.getLastCommandEnd();
			endSeen = ceFall;
			plan();
			break;
		case PH_LAND:
		case PH_DRAIN:
			if (due > time) {
				setSyncPoint(due);
				return;
			}
			if (phase == PH_DRAIN) {
				core.finishRun();
				phase = PH_IDLE;
				return;
			}
			// A CPU command written while this one was due goes first;
			// ours waits for it rather than cutting in.
			if (vdpBusy(time)) {
				phase = PH_WAIT_CE;
				break;
			}
			// One the CPU both started and finished since the plan moves it.
			if (EmuTime end = engine.getLastCommandEnd(); end != endSeen) {
				ceFall = end;
				endSeen = end;
				plan();
				break;
			}
			issue(time);
			break;
		default:
			return;
		}
	}
}

void Geo3D::startRun(EmuTime time)
{
	runTime = time;
	issued = 0;
	faces = core.facesOn();
	phase = PH_START;
	pump(time);
}

void Geo3D::executeUntil(EmuTime time)
{
	if (core.isRunning()) pump(time);
}

// base+5 (e.g. 0x8D, 0x9D) has bit 1 clear, base+7 has it set
static bool isDataPort(uint16_t port) { return (port & 0x02) != 0; }

uint8_t Geo3D::readIO(uint16_t port, EmuTime time)
{
	if (core.isRunning()) pump(time);     // status as of this very read
	uint32_t ec, edgeEnd;
	statusClock(time, ec, edgeEnd);
	return isDataPort(port) ? core.readData(ec, edgeEnd)
	                        : core.readStatus(ec, edgeEnd);
}

uint8_t Geo3D::peekIO(uint16_t port, EmuTime time) const
{
	uint32_t ec, edgeEnd;
	statusClock(time, ec, edgeEnd);
	return isDataPort(port) ? core.peekData(ec, edgeEnd)
	                        : core.readStatus(ec, edgeEnd);
}

void Geo3D::writeIO(uint16_t port, uint8_t value, EmuTime time)
{
	if (!isDataPort(port)) {
		core.writeIndex(value);
		return;
	}
	bool wasRunning = core.isRunning();
	core.writeData(value);
	if (!wasRunning && core.isRunning()) startRun(time);
}

// version 1: Alex Moncks' device, no timing (its core layout is not read)
// version 2: the engine timing
template<typename Archive>
void Geo3D::serialize(Archive& ar, unsigned version)
{
	ar.template serializeBase<MSXDevice>(*this);
	ar.template serializeBase<Schedulable>(*this);
	std::vector<uint8_t> state;
	if constexpr (!Archive::IS_LOADER) state = core.saveState();
	ar.serialize("core", state);
	if (ar.versionAtLeast(version, 2)) {
		ar.serialize("phase",     phase,
		             "runTime",   runTime,
		             "issued",    issued,
		             "lastReady", lastReady,
		             "ready",     ready,
		             "issueEnd",  issueEnd,
		             "ceFall",    ceFall,
		             "endSeen",   endSeen,
		             "nextReady", nextReady,
		             "nextEnd",   nextEnd,
		             "due",       due,
		             "faces",     faces);
	}
	if constexpr (Archive::IS_LOADER) {
		if (ar.versionAtLeast(version, 2)) {
			core.loadState(state);
		} else {
			core.reset();
		}
		if (!core.isRunning()) {
			phase = PH_IDLE;
		} else if (phase < PH_WAIT_CE || phase > PH_START) {
			// a damaged phase: issue the RUN again from its start
			issued = 0;
			phase = PH_START;
		}
	}
}
INSTANTIATE_SERIALIZE_METHODS(Geo3D);
REGISTER_MSXDEVICE(Geo3D, "Geo3D");

} // namespace openmsx
