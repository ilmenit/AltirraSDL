//	AltirraSDL - persisted input-map selections

#include <stdafx.h>

#include "input_selection.h"

#include "inputmanager.h"
#include "inputmap.h"
#include "inputdefs.h"
#include "netplay/netplay_glue.h"
#include "settings.h"
#include "simulator.h"

#include <vd2/system/refcount.h>
#include <vd2/system/registry.h>
#include <vd2/system/vdalloc.h>
#include <vd2/system/VDString.h>

#include <algorithm>
#include <cwctype>

extern ATSimulator g_sim;
extern void ATRegistryFlushToDisk();

#if defined(__EMSCRIPTEN__)
extern "C" void ATWasmSyncFSOut();
#endif

namespace ATInputSelection {

namespace {

bool ContainsCI(const wchar_t *haystack, const wchar_t *needle) {
	if (!haystack || !needle || !*needle)
		return false;

	for (; *haystack; ++haystack) {
		size_t i = 0;
		while (needle[i] && haystack[i]
			&& std::towlower((wint_t)haystack[i])
				== std::towlower((wint_t)needle[i]))
		{
			++i;
		}

		if (!needle[i])
			return true;
	}

	return false;
}

constexpr char kActiveMapNames[] = "Input: Active map names";
constexpr char kSelectionEdited[] = "Input: SDL selection edited";
constexpr wchar_t k5200KeyboardMap[] =
	L"Keyboard -> 5200 Controller (absolute; port 1)";

bool s_hardwareDefaultsDirty = true;

bool ReadSavedSelection(VDStringW& names, bool& edited) {
	// Match ATExchangeSettings(): a child only supplies Input when that
	// category is both enabled and saved; otherwise it inherits from the
	// first ancestor that does.  Looking only at the current profile would
	// seed defaults over an inherited user selection.
	uint32 profileId = ATSettingsGetCurrentProfileId();
	vdfastvector<uint32> seenProfiles;

	for (;;) {
		if (std::find(seenProfiles.begin(), seenProfiles.end(), profileId)
			!= seenProfiles.end())
		{
			profileId = 0;
		}
		seenProfiles.push_back(profileId);

		const ATSettingsCategory enabled =
			ATSettingsProfileGetCategoryMask(profileId);
		const ATSettingsCategory saved =
			ATSettingsProfileGetSavedCategoryMask(profileId);
		if ((enabled & kATSettingsCategory_Input)
			&& (!profileId || (saved & kATSettingsCategory_Input)))
		{
			VDStringA path;
			path.sprintf("Profiles\\%08X", profileId);
			VDRegistryAppKey key(path.c_str(), false);
			edited = key.isReady() && key.getBool(kSelectionEdited, false);
			return key.isReady() && key.getString(kActiveMapNames, names);
		}

		if (!profileId)
			return false;

		profileId = ATSettingsProfileGetParent(profileId);
	}
}

bool IsDefaultPort1Map(const ATInputMap& map, bool is5200) {
	if (!map.UsesPhysicalPort(0) || map.GetSpecificInputUnit() != -1)
		return false;

	const ATInputControllerType type = is5200
		? kATInputControllerType_5200Controller
		: kATInputControllerType_Joystick;
	if (!map.HasControllerType(type))
		return false;

	const wchar_t *name = map.GetName();
	if (is5200) {
		// Do not enable both keyboard modes: they bind the same keys with
		// incompatible absolute/relative semantics.  Use one keyboard map
		// and one game-controller map so the sources compose cleanly.
		return !wcscmp(name, k5200KeyboardMap)
			|| !wcscmp(name, L"Xbox 360 Controller -> 5200 Controller (relative; port 1)");
	}

	return ContainsCI(name, L"Arrow Keys")
		|| ContainsCI(name, L"Numpad")
		|| ContainsCI(name, L"Gamepad");
}

// Copy built-in presets only when they were absent from the profile's Input
// Maps category. Existing maps retain all bindings, including edited presets.
void ActivateDefaultPort1Maps(ATInputManager& im, bool is5200) {
	for (uint32 i = 0; i < im.GetPresetInputMapCount(); ++i) {
		vdrefptr<ATInputMap> preset;
		if (!im.GetPresetInputMapByIndex(i, ~preset)
			|| !IsDefaultPort1Map(*preset, is5200))
			continue;

		vdrefptr<ATInputMap> installed;
		for (uint32 j = 0; j < im.GetInputMapCount(); ++j) {
			vdrefptr<ATInputMap> candidate;
			if (im.GetInputMapByIndex(j, ~candidate)
				&& IsDefaultPort1Map(*candidate, is5200)
				&& !wcscmp(candidate->GetName(), preset->GetName()))
			{
				installed = candidate;
				break;
			}
		}

		if (!installed) {
			AssignUniqueName(im, *preset, preset->GetName());
			im.AddInputMap(preset);
			installed = preset;
		}

		im.ActivateInputMap(installed, true);
	}
}

bool MatchesPreset(const ATInputMap& map, const ATInputMap& preset) {
	if (map.GetControllerCount() != preset.GetControllerCount()
		|| map.GetMappingCount() != preset.GetMappingCount()
		|| map.GetSpecificInputUnit() != preset.GetSpecificInputUnit())
		return false;

	for (uint32 i = 0; i < map.GetControllerCount(); ++i) {
		const auto& a = map.GetController(i);
		const auto& b = preset.GetController(i);
		if (a.mType != b.mType || a.mIndex != b.mIndex)
			return false;
	}
	for (uint32 i = 0; i < map.GetMappingCount(); ++i) {
		const auto& a = map.GetMapping(i);
		const auto& b = preset.GetMapping(i);
		if (a.mInputCode != b.mInputCode || a.mControllerId != b.mControllerId
			|| a.mCode != b.mCode)
			return false;
	}
	return true;
}

bool IsStock5200Keyboard(ATInputManager& im, const ATInputMap& map) {
	if (wcscmp(map.GetName(), k5200KeyboardMap))
		return false;

	for (uint32 i = 0; i < im.GetPresetInputMapCount(); ++i) {
		vdrefptr<ATInputMap> preset;
		if (im.GetPresetInputMapByIndex(i, ~preset)
			&& !wcscmp(preset->GetName(), k5200KeyboardMap))
			return MatchesPreset(map, *preset);
	}
	return false;
}

void Flush() {
	if (ATSettingsGetTemporaryProfileMode())
		return;

	ATRegistryFlushToDisk();
#if defined(__EMSCRIPTEN__)
	ATWasmSyncFSOut();
#endif
}

void SaveEditedSelection(ATSettingsCategory categories) {
	if (ATSettingsGetTemporaryProfileMode()
		|| ATSettingsGetBootstrapProfileMode())
		return;

	const ATSettingsLoadSaveCallback markEdited =
		[](uint32, ATSettingsCategory mask, VDRegistryKey& key) {
			if (mask & kATSettingsCategory_Input)
				key.setBool(kSelectionEdited, true);
		};
	ATSettingsRegisterSaveCallback(&markEdited);
	const vdscopeexit unregister([&] {
		ATSettingsUnregisterSaveCallback(&markEdited);
	});
	ATSaveSettings(categories);
	Flush();
}

} // namespace

void CommitSelections() {
	SaveEditedSelection(kATSettingsCategory_Input);
}

void CommitMapsAndSelections() {
	SaveEditedSelection((ATSettingsCategory)(kATSettingsCategory_InputMaps
		| kATSettingsCategory_Input));
}

void AssignUniqueName(ATInputManager& im, ATInputMap& map,
	const wchar_t *requestedName)
{
	VDStringW base(requestedName && *requestedName
		? requestedName : L"Input map");
	// The shared selection format uses one map name per line.
	for (wchar_t& c : base) {
		if (c == L'\r' || c == L'\n')
			c = L' ';
	}
	VDStringW candidate(base);

	for (uint32 suffix = 2;; ++suffix) {
		bool exists = false;
		const uint32 count = im.GetInputMapCount();
		for (uint32 i = 0; i < count; ++i) {
			vdrefptr<ATInputMap> other;
			if (im.GetInputMapByIndex(i, ~other) && other
				&& other.get() != &map
				&& !wcscmp(other->GetName(), candidate.c_str()))
			{
				exists = true;
				break;
			}
		}

		if (!exists) {
			map.SetName(candidate.c_str());
			return;
		}

		candidate.sprintf(L"%ls (%u)", base.c_str(), suffix);
	}
}

void NormalizeMapNames(ATInputManager& im) {
	if (ATSettingsGetTemporaryProfileMode()
		|| ATSettingsGetBootstrapProfileMode())
		return;

	bool changed = false;
	const uint32 count = im.GetInputMapCount();
	for (uint32 i = 0; i < count; ++i) {
		vdrefptr<ATInputMap> map;
		if (!im.GetInputMapByIndex(i, ~map) || !map)
			continue;

		VDStringW oldName(map->GetName());
		AssignUniqueName(im, *map, oldName.c_str());
		changed |= oldName != map->GetName();
	}

	if (changed) {
		ATSaveSettings((ATSettingsCategory)(kATSettingsCategory_InputMaps
			| kATSettingsCategory_Input));
		Flush();
	}
}

void Toggle(ATInputManager& im, ATInputMap *map) {
	if (!map)
		return;

	im.ActivateInputMap(map, !im.IsInputMapEnabled(map));
	CommitSelections();
}

void ClearPort(ATInputManager& im, int portIdx) {
	const uint32 count = im.GetInputMapCount();

	for (uint32 i = 0; i < count; ++i) {
		vdrefptr<ATInputMap> map;
		if (im.GetInputMapByIndex(i, ~map) && map
			&& map->UsesPhysicalPort(portIdx)
			&& im.IsInputMapEnabled(map))
		{
			im.ActivateInputMap(map, false);
		}
	}

	// Persist even when the port was already empty: selecting "None" is
	// an explicit choice that must prevent first-run defaults on restart.
	CommitSelections();
}

void InvalidateHardwareDefaults() {
	s_hardwareDefaultsDirty = true;
}

void UpdateHardwareDefaults() {
	static bool sawHardware = false;
	static bool was5200 = false;
	auto *im = g_sim.GetInputManager();
	if (!im || ATSettingsGetBootstrapProfileMode()
		|| ATNetplayGlue::IsSessionEngaged())
		return;

	const bool is5200 = im->Is5200Mode();
	if (sawHardware && was5200 == is5200 && !s_hardwareDefaultsDirty)
		return;

	const bool hardwareChanged = sawHardware && was5200 != is5200;
	sawHardware = true;
	was5200 = is5200;
	s_hardwareDefaultsDirty = false;

	VDStringW saved;
	bool edited = false;
	const bool hasSaved = ReadSavedSelection(saved, edited);
	if (hasSaved && saved.empty())
		return; // The user explicitly selected None.

	uint32 compatible = 0;
	bool otherHardwareActive = false;
	vdrefptr<ATInputMap> stockKeyboard;
	for (uint32 i = 0; i < im->GetInputMapCount(); ++i) {
		vdrefptr<ATInputMap> map;
		if (!im->GetInputMapByIndex(i, ~map) || !im->IsInputMapEnabled(map))
			continue;

		for (uint32 j = 0; j < map->GetControllerCount(); ++j) {
			const auto& controller = map->GetController(j);
			const auto port = controller.mType == kATInputControllerType_Paddle
				? controller.mIndex >> 1 : controller.mIndex;
			if (port != 0 || controller.mType == kATInputControllerType_Console
				|| controller.mType == kATInputControllerType_InputState)
				continue;

			const bool controller5200 = ATInputIs5200ControllerType(controller.mType);
			if (controller5200 == is5200) {
				++compatible;
				if (is5200 && IsStock5200Keyboard(*im, *map))
					stockKeyboard = map;
			} else {
				otherHardwareActive = true;
			}
		}
	}

	// Older profile loading selected only the stock absolute keyboard.
	// Keep its mappings and add the stock controller if the selection
	// exactly matches that fallback. Explicit/customized choices are kept.
	if (is5200 && compatible == 1 && stockKeyboard && !edited
		&& (!hasSaved || saved == k5200KeyboardMap))
	{
		ActivateDefaultPort1Maps(*im, true);
		return;
	}

	// A manual machine switch may keep the other machine's map selection.
	// Supply this machine's defaults without turning its older maps off.
	if (!compatible && (is5200 || hardwareChanged)
		&& (!hasSaved || otherHardwareActive))
		ActivateDefaultPort1Maps(*im, is5200);
}

void SeedDefaultsIfNoSelection() {
	VDStringW saved;
	bool edited = false;
	if (ATSettingsGetTemporaryProfileMode()
		|| ATSettingsGetBootstrapProfileMode()
		|| ReadSavedSelection(saved, edited))
		return;

	ATInputManager *im = g_sim.GetInputManager();
	if (!im)
		return;

	const bool is5200 = im->Is5200Mode();
	const uint32 count = im->GetInputMapCount();

	// LoadSelections() chooses a single 5200 map when no state exists.
	// Replace that fallback with the SDL multi-source first-run default.
	for (uint32 i = 0; i < count; ++i) {
		vdrefptr<ATInputMap> map;
		if (im->GetInputMapByIndex(i, ~map) && map
			&& map->UsesPhysicalPort(0))
		{
			im->ActivateInputMap(map, false);
		}
	}

	if (is5200) {
		ActivateDefaultPort1Maps(*im, true);
	} else {
		for (uint32 i = 0; i < count; ++i) {
			vdrefptr<ATInputMap> map;
			if (im->GetInputMapByIndex(i, ~map) && map
				&& IsDefaultPort1Map(*map, false))
			{
				im->ActivateInputMap(map, true);
			}
		}
	}

	ATSaveSettings(kATSettingsCategory_Input);
	Flush();
}

} // namespace ATInputSelection
