// AltirraSDL - optional Joy2B / Joy2B+ touch joystick buttons
#include <stdafx.h>
#include "joy2b.h"
#include "simulator.h"
#include "devicemanager.h"
#include "netplay/netplay_input.h"
#include <at/atcore/deviceport.h>

extern ATSimulator g_sim;

void ATTouchJoy2B_Update(int buttonCount, bool fire2, bool fire3) {
	// Use a dedicated contributor to port 1. Releasing it restores any
	// other mapped devices without changing their mappings or state.
	static vdrefptr<IATDeviceControllerPort> port;
	static int connected = 1;

	if (buttonCount < 2 || g_sim.GetHardwareMode() == kATHardwareMode_5200
		|| ATNetplayInput::IsActive()) {
		port = nullptr;
		connected = 1;
		return;
	}

	if (!port) {
		auto *dm = g_sim.GetDeviceManager();
		auto *pm = dm ? dm->GetService<IATDevicePortManager>() : nullptr;
		if (!pm)
			return;

		pm->AllocControllerPort(0, ~port);
	}

	// https://github.com/ascrnet/Joy2Bplus/blob/master/TestJ2b.asm
	// Fire 2 and 3 pull POT0 and POT1 to ground ($E4). The pull-ups
	// charge connected lines immediately when released. Establish the
	// pull-up on connection even if the first event is a press.
	if (connected < 2)
		port->SetPotPosition(false, 0);
	port->SetPotHiresPosition(false, 0, fire2);
	if (buttonCount >= 3) {
		if (connected < 3)
			port->SetPotPosition(true, 0);
		port->SetPotHiresPosition(true, 0, fire3);
	} else if (connected >= 3) {
		port->ResetPotPosition(true);
	}
	connected = buttonCount;
}
