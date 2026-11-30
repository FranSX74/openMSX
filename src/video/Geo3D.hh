// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Alex Moncks
// Engine timing after Hesoten's blueMSX+ geo3d device (Geo3DDevice.c).
//
// Geo3D: the geo3d 3D coprocessor (V9968_Cartridge, geo3d/) as an openMSX
// device. Two I/O ports: base+5 (index write / status read) and base+7
// (data). On RUN, Geo3DCore computes the whole LINE/LRMM command list of the
// frame, each command stamped with the engine clock (ec, 2 per 21.477 MHz
// tick) at which the RTL's producer has it ready. This device hands them to
// the VDP command engine on that timeline: a command lands once it is ready,
// the VDP has finished the previous one (CE fell) and the issuer has written
// its registers, one ec per byte. RUN busy (status bit 0) clears when the
// producer reaches R_DRAIN, after the last command has finished; the status
// bits of the transform and edge/face phases follow the same clock.

#ifndef GEO3D_HH
#define GEO3D_HH

#include "Geo3DCore.hh"
#include "MSXDevice.hh"
#include "Schedulable.hh"

#include "EmuTime.hh"

#include <cstdint>
#include <string>

namespace openmsx {

class VDP;

class Geo3D final : public MSXDevice, public Schedulable
{
public:
	explicit Geo3D(const DeviceConfig& config);

	void init() override;
	void reset(EmuTime time) override;
	[[nodiscard]] uint8_t readIO(uint16_t port, EmuTime time) override;
	[[nodiscard]] uint8_t peekIO(uint16_t port, EmuTime time) const override;
	void writeIO(uint16_t port, uint8_t value, EmuTime time) override;

	template<typename Archive>
	void serialize(Archive& ar, unsigned version);

	// Where a RUN stands: about to start, waiting for the VDP to finish a
	// command, for the next command to land in R#46, or for RUN busy to
	// clear.
	enum Phase : int { PH_IDLE, PH_WAIT_CE, PH_LAND, PH_DRAIN, PH_START };

private:
	// Schedulable
	void executeUntil(EmuTime time) override;

	void startRun(EmuTime time);
	// Plays the RUN up to 'time', then sets the sync point for what comes next.
	void pump(EmuTime time);
	void plan();
	void issue(EmuTime time);

	[[nodiscard]] bool vdpBusy(EmuTime time) const;
	[[nodiscard]] EmuTime pendingReady(uint32_t readyEc) const;
	[[nodiscard]] bool producerEnd(EmuTime& end) const;
	void statusClock(EmuTime time, uint32_t& ec, uint32_t& edgeEnd) const;

	Geo3DCore core;
	std::string vdpName;
	VDP* vdp = nullptr;

	int phase = PH_IDLE;
	EmuTime runTime{EmuTime::zero()};   // when RUN was written
	unsigned issued = 0;                // commands of this RUN written so far
	uint32_t lastReady = 0;             // producer clock (ec) of the last one written
	EmuTime ready{EmuTime::zero()};     // P: when it entered the holding register
	EmuTime issueEnd{EmuTime::zero()};  // E: when its last register was written
	EmuTime ceFall{EmuTime::zero()};    // C: when the VDP finished the command before
	EmuTime endSeen{EmuTime::zero()};   // the VDP's last end time when the plan was made
	EmuTime nextReady{EmuTime::zero()}; // P and E of the command due to land
	EmuTime nextEnd{EmuTime::zero()};
	EmuTime due{EmuTime::zero()};       // when it lands, or when RUN busy clears
	bool faces = false;                 // the RUN fills faces: its LINEs are fill rows
};
SERIALIZE_CLASS_VERSION(Geo3D, 2);

} // namespace openmsx

#endif
