// SDL frontend for Altirra's physical disk editor.

#include <stdafx.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>
#include <vector>

#include <at/atio/diskimage.h>
#include <vd2/system/filesys.h>
#include <vd2/system/strutil.h>
#include <vd2/system/text.h>
#include "imgui.h"
#include "netplay/netplay_glue.h"
#include "diskinterface.h"
#include "simulator.h"
#include "uidiskeditoractions.h"
#include "ui_file_dialog_sdl3.h"
#include "ui_main.h"

namespace {

enum class FileAction { None, New, Open, Mounted, CloseImage, CloseWindow };

constexpr SDL_DialogFileFilter kSaveFilters[] = {
	{"ATR disk image", "atr"}, {"ATX disk image", "atx"},
	{"PRO (P2) disk image", "pro"}, {"PRO (P3) disk image", "pro"},
	{"DCM disk image", "dcm"}, {"XFD disk image", "xfd"}
};
constexpr ATDiskImageFormat kSaveFormats[] = {
	kATDiskImageFormat_ATR, kATDiskImageFormat_ATX,
	kATDiskImageFormat_P2, kATDiskImageFormat_P3,
	kATDiskImageFormat_DCM, kATDiskImageFormat_XFD
};

struct Sector {
	uint32 virtualIndex;
	uint32 physicalIndex;
};

struct Editor {
	bool open = false;
	bool picker = false;
	bool applying = false;
	bool rebuild = false;
	FileAction confirm = FileAction::None;
	bool orderColors = false;
	bool errorColors = true;
	bool editData = false;
	int view = 0;
	int scope = 0;
	int tool = 0;
	int selected = -1;
	ATUINewDiskSettings newDisk;
	int track = 0;
	int dragSector = -1;
	float dragOffset = 0;
	ATDiskInterface *drive = nullptr;
	vdrefptr<IATEditableDiskImage> image;
	vdrefptr<IATEditableDiskImage> saveImage;
	ATDiskInterface *saveDrive = nullptr;
	std::vector<Sector> sectors;
	std::vector<vdrefptr<ATUIDiskEditorAction>> history;
	size_t historyPos = 0;
	std::vector<uint8> data;
	VDStringA error;
	VDStringA name;
	IATEditableDiskImage::DiskEditHandler listener = [this](ATDiskEditEvent event, uint32, uint32) {
		if (!applying) {
			history.clear();
			historyPos = 0;
			editData = false;
			dragSector = -1;
		}
		if (event != ATDiskEditEvent::PhysSectorChanged)
			rebuild = true;
	};

	void SetImage(IATEditableDiskImage *newImage, ATDiskInterface *newDrive = nullptr) {
		if (image)
			image->RemoveDiskEditHandler(&listener);
		image = newImage;
		drive = newDrive;
		name = newDrive && newDrive->GetPath() ? VDTextWToU8(newDrive->GetPath(), -1) : VDStringA("New disk image");
		if (image)
			image->AddDiskEditHandler(&listener);
		sectors.clear();
		history.clear();
		historyPos = 0;
		selected = -1;
		track = 0;
		dragSector = -1;
		editData = false;
		rebuild = true;
	}

	void Execute(vdrefptr<ATUIDiskEditorAction>& action) {
		applying = true;
		try {
			action->Execute(*image, action);
			applying = false;
		} catch (...) {
			applying = false;
			throw;
		}
		if (drive)
			drive->OnDiskModified();
	}

	void Apply(vdrefptr<ATUIDiskEditorAction> action) {
		history.reserve(historyPos + 1);
		Execute(action);
		history.resize(historyPos);
		history.push_back(std::move(action));
		++historyPos;
		if (historyPos > 100) {
			history.erase(history.begin());
			--historyPos;
		}
	}

	void ReadSector(int row) {
		const auto& sector = sectors[row];
		ATDiskPhysicalSectorInfo info;
		image->GetPhysicalSectorInfo(sector.physicalIndex, info);
		data.resize((info.mFDCStatus & 0x10) ? std::min(info.mImageSize, info.mPhysicalSize) : 0);
		if (!data.empty()) {
			image->ReadPhysicalSector(sector.physicalIndex, data.data(), (uint32)data.size());
			editData = true;
		}
	}
};

Editor g_editor;

void OnOpen(void *, const char *const *files, int) {
	auto& e = g_editor;
	e.picker = false;
	if (!e.open || !files || !*files)
		return;
	try {
		vdrefptr<IATDiskImage> image;
		ATLoadDiskImage(VDTextU8ToW(ATUISelectedMediaPath(*files)).c_str(), ~image);
		auto *editable = vdpoly_cast<IATEditableDiskImage *>(image.get());
		if (!editable)
			throw VDException("The selected disk image is not editable.");
		e.SetImage(editable);
		e.name = *files;
	} catch (const VDException& ex) {
		e.error = ex.c_str();
	}
}

void OnSaveAs(void *, const char *const *files, int filter) {
	auto& e = g_editor;
	e.picker = false;
	auto image = std::move(e.saveImage);
	auto *drive = std::exchange(e.saveDrive, nullptr);
	if (!e.open || !image || !files || !*files)
		return;
	if (e.image.get() != image.get() || e.drive != drive || (drive && drive->GetDiskImage() != image.get())) {
		e.error = "The disk image changed while Save As was open.";
		return;
	}
	if (drive && ATNetplayGlue::IsSessionEngaged()) {
		e.error = "Cannot save a mounted disk during an online session.";
		return;
	}
	try {
		const auto path = VDTextU8ToW(ATUISelectedMediaPath(*files));
		ATDiskImageFormat format = kATDiskImageFormat_ATR;
		if (filter >= 0 && filter < (int)std::size(kSaveFormats)) {
			format = kSaveFormats[filter];
		} else {
			const wchar_t *ext = VDFileSplitExt(path.c_str());
			if (!vdwcsicmp(ext, L".atx"))
				format = kATDiskImageFormat_ATX;
			else if (!vdwcsicmp(ext, L".pro"))
				format = image->GetImageFormat() == kATDiskImageFormat_P2 ? kATDiskImageFormat_P2 : kATDiskImageFormat_P3;
			else if (!vdwcsicmp(ext, L".dcm"))
				format = kATDiskImageFormat_DCM;
			else if (!vdwcsicmp(ext, L".xfd"))
				format = kATDiskImageFormat_XFD;
		}
		if (drive)
			drive->SaveDiskAs(path.c_str(), format);
		else
			image->Save(path.c_str(), format);
		e.name = *files;
	} catch (const VDException& ex) {
		e.error = ex.c_str();
	}
}

void SaveAs(Editor& e, SDL_Window *window) {
	e.saveImage = e.image;
	e.saveDrive = e.drive;
	e.picker = true;
	ATUIShowSaveFileDialog('dedi', OnSaveAs, nullptr, window, kSaveFilters,
		(int)std::size(kSaveFilters), nullptr, true);
}

void ApplyFileAction(Editor& e, FileAction action, SDL_Window *window) {
	switch (action) {
		case FileAction::New:
			ImGui::OpenPopup("New Disk Image");
			break;
		case FileAction::Open: {
			static constexpr SDL_DialogFileFilter filters[] = {
				{"Disk images", "atr;atx;pro;dcm;xfd;zip;gz;arc"}, {"All files", "*"}
			};
			e.picker = true;
			ATUIShowOpenFileDialog('dedi', OnOpen, nullptr, window, filters, 2, false, nullptr, true);
			break;
		}
		case FileAction::Mounted:
			ImGui::OpenPopup("Select Mounted Disk Image");
			break;
		case FileAction::CloseImage:
		case FileAction::CloseWindow:
			e.SetImage(nullptr);
			e.open = action != FileAction::CloseWindow;
			break;
		case FileAction::None:
			break;
	}
}

void EditSectorCount(Editor& e, bool duplicate) {
	const auto selected = e.sectors[e.selected];
	if (duplicate) {
		ATDiskPhysicalSectorInfo info;
		e.image->GetPhysicalSectorInfo(selected.physicalIndex, info);
		std::vector<uint8> data(info.mImageSize);
		if (!data.empty())
			e.image->ReadPhysicalSector(selected.physicalIndex, data.data(), info.mImageSize);
		info.mRotPos += 0.02f;
		info.mRotPos -= std::floor(info.mRotPos);
		e.image->AddPhysicalSector(selected.virtualIndex, info, true, data.data(), data.size());
	} else {
		e.image->RemovePhysicalSector(selected.physicalIndex);
	}
	// A command in flight may have cached the index of a deleted sector.
	if (e.drive)
		e.drive->OnDiskChanged(false);
}

bool InScope(const Editor& e, const Sector& sector, uint32 spt, float angle, float anchorAngle) {
	const Sector& anchor = e.sectors[e.dragSector];
	const uint32 track = sector.virtualIndex / spt;
	const uint32 anchorTrack = anchor.virtualIndex / spt;
	switch (e.scope) {
		case 0: return sector.physicalIndex == anchor.physicalIndex;
		case 1: return track == anchorTrack && angle >= anchorAngle;
		case 2: return track == anchorTrack;
		case 3: return track >= anchorTrack;
		default: return true;
	}
}

struct Rotation {
	float anchorAngle = 0;
	float spreadScale = 1;
	uint32 firstTrack = 0;
};

Rotation GetRotation(const Editor& e, uint32 spt) {
	Rotation rotation;
	if (e.dragSector < 0)
		return rotation;
	const Sector& anchor = e.sectors[e.dragSector];
	ATDiskPhysicalSectorInfo info;
	e.image->GetPhysicalSectorInfo(anchor.physicalIndex, info);
	rotation.anchorAngle = info.mRotPos;
	rotation.firstTrack = e.scope == 4 ? 0 : anchor.virtualIndex / spt;
	if (e.tool == 2) {
		float maxDelta = 0;
		for (const Sector& sector : e.sectors) {
			e.image->GetPhysicalSectorInfo(sector.physicalIndex, info);
			if (InScope(e, sector, spt, info.mRotPos, rotation.anchorAngle)) {
				const float delta = info.mRotPos - rotation.anchorAngle;
				maxDelta = std::max(maxDelta, delta - std::floor(delta));
			}
		}
		if (maxDelta > 0.00001f)
			rotation.spreadScale = std::max(0.00001f, 1 + e.dragOffset / maxDelta);
	}
	return rotation;
}

float EditedPosition(const Editor& e, const Sector& sector, uint32 spt, float pos, const Rotation& rotation) {
	if (e.dragSector < 0 || !InScope(e, sector, spt, pos, rotation.anchorAngle))
		return pos;
	if (e.tool == 2) {
		const float delta = pos - rotation.anchorAngle;
		pos = rotation.anchorAngle + (delta - std::floor(delta)) * rotation.spreadScale;
	} else if (e.tool == 3) {
		const float skew = std::copysign(e.dragOffset * e.dragOffset, e.dragOffset);
		pos += skew * (float)(sector.virtualIndex / spt - rotation.firstTrack);
	} else {
		pos += e.dragOffset;
	}
	return pos - std::floor(pos);
}

void UpdatePosition(Editor& e, uint32 spt, const Rotation& rotation) {
	vdrefptr<ATUIDiskEditorActionUpdatePSecInfos> action(new ATUIDiskEditorActionUpdatePSecInfos);
	for (const auto& sector : e.sectors) {
		ATDiskPhysicalSectorInfo info;
		e.image->GetPhysicalSectorInfo(sector.physicalIndex, info);
		const float pos = EditedPosition(e, sector, spt, info.mRotPos, rotation);
		if (pos != info.mRotPos) {
			const auto expected = info;
			info.mRotPos = pos;
			action->mSectorEdits.push_back({sector.virtualIndex, sector.physicalIndex, info, expected});
		}
	}
	if (!action->mSectorEdits.empty())
		e.Apply(vdrefptr<ATUIDiskEditorAction>(action.get()));
}

void RenderGraphic(Editor& e, uint32 spt, uint32 trackCount) {
	if (e.dragSector >= 0 && ImGui::IsMouseDown(0))
		e.dragOffset = ImGui::GetMouseDragDelta(0, 0).x * 0.0004f;
	const Rotation rotation = GetRotation(e, spt);
	const ImVec2 origin = ImGui::GetCursorScreenPos();
	const ImVec2 avail = ImGui::GetContentRegionAvail();
	const ImVec2 area(std::max(avail.x, 100.0f), std::max(avail.y, 100.0f));
	ImGui::InvisibleButton("Sector layout", area);
	const bool hovered = ImGui::IsItemHovered();
	const ImVec2 mouse = ImGui::GetIO().MousePos;
	ImDrawList& draw = *ImGui::GetWindowDrawList();
	draw.PushClipRect(origin, ImVec2(origin.x + area.x, origin.y + area.y), true);
	const ImVec2 center(origin.x + area.x / 2, origin.y + area.y / 2);
	const float radius = std::min(area.x, area.y) * 0.47f;
	const float band = radius * 0.72f / (float)trackCount;
	constexpr float tau = 6.28318530718f;
	int hit = -1;
	float best = 100.0f;
	for (size_t i = 0; i < e.sectors.size(); ++i) {
		const Sector& row = e.sectors[i];
		const uint32 track = row.virtualIndex / spt;
		if (e.view == 1 && track != (uint32)e.track)
			continue;
		ATDiskPhysicalSectorInfo info;
		e.image->GetPhysicalSectorInfo(row.physicalIndex, info);
		ImU32 color = IM_COL32(111, 157, 110, 255);
		if (e.orderColors)
			color = ImGui::ColorConvertFloat4ToU32(ImColor::HSV((float)(row.virtualIndex % spt) / (float)spt, 0.55f, 0.85f));
		if (e.errorColors && info.mFDCStatus != 0xFF)
			color = IM_COL32(222, 131, 73, 255);
		if ((int)i == e.selected)
			color = IM_COL32(110, 200, 255, 255);
		if (!e.view) {
			const float r = radius - band * (float)track;
			const float angle = EditedPosition(e, row, spt, info.mRotPos, rotation) * tau;
			const float length = std::min(0.75f / (float)spt,
				std::max(0.003f, (float)info.mPhysicalSize * (info.mbMFM ? 0.00020f : 0.00039f)));
			draw.PathArcTo(center, r, angle, angle + tau * length);
			draw.PathStroke(color, 0, std::max(1.0f, band * 0.8f));
			const float x = mouse.x - center.x, y = mouse.y - center.y;
			const float distance = std::abs(std::hypot(x, y) - r);
			float turn = std::atan2(y, x) / tau - angle / tau;
			turn -= std::floor(turn);
			if (distance < std::max(3.0f, band * 0.52f) && turn < length && distance < best) {
				best = distance;
				hit = (int)i;
			}
		} else {
			const float cell = area.x / (float)spt;
			const float h = e.view == 1 ? area.y * 0.24f : area.y / (float)trackCount;
			const float x = origin.x + (e.view == 1 ? area.x * EditedPosition(e, row, spt, info.mRotPos, rotation) : cell * (float)(row.virtualIndex % spt));
			const float y = origin.y + (e.view == 1 ? area.y * 0.35f : h * (float)track);
			const ImVec2 end(std::min(origin.x + area.x, x + cell * 0.92f), y + h * 0.86f);
			draw.AddRectFilled(ImVec2(x, y), end, color);
			if (mouse.x >= x && mouse.y >= y && mouse.x < end.x && mouse.y < end.y)
				hit = (int)i;
		}
	}
	draw.PopClipRect();
	if (hovered && hit >= 0 && ImGui::IsMouseClicked(0)) {
		e.selected = hit;
		if (ImGui::IsMouseDoubleClicked(0))
			e.ReadSector(hit);
		else if (e.tool) {
			e.dragSector = hit;
			e.dragOffset = 0;
			ImGui::ResetMouseDragDelta();
		}
	}
	if (e.dragSector >= 0 && !ImGui::IsMouseDown(0)) {
		try {
			if (std::abs(e.dragOffset) > 0.0001f)
				UpdatePosition(e, spt, rotation);
		} catch (const VDException& ex) {
			e.error = ex.c_str();
		}
		e.dragSector = -1;
	}
	if (hovered && hit >= 0)
		ImGui::SetTooltip("Sector %u", e.sectors[hit].virtualIndex + 1);
}

void RenderSectors(Editor& e) {
	const auto geometry = e.image->GetGeometry();
	const uint32 spt = std::max<uint32>(geometry.mSectorsPerTrack, 1);
	const uint32 trackCount = std::max<uint32>(1, (e.image->GetVirtualSectorCount() + spt - 1) / spt);
	if (e.rebuild) {
		e.sectors.clear();
		for (uint32 v = 0; v < e.image->GetVirtualSectorCount(); ++v)
			for (const auto& ps : e.image->GetPhysicalSectorsForVirtualSector(v))
				e.sectors.push_back({v, ps.mPhysIndex});
		e.rebuild = false;
		e.selected = -1;
		e.dragSector = -1;
	}
	if (e.view == 1)
		ImGui::SliderInt("Track", &e.track, 0, (int)trackCount - 1);
	if (e.view != 3) {
		RenderGraphic(e, spt, trackCount);
		return;
	}
	if (!ImGui::BeginTable("Sectors", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY))
		return;
	for (const char *name : {"Sector", "Size", "Encoding", "Position", "FDC status"})
		ImGui::TableSetupColumn(name);
	ImGui::TableHeadersRow();
	ImGuiListClipper clipper;
	clipper.Begin((int)e.sectors.size());
	while (clipper.Step()) {
		for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
			const auto& row = e.sectors[i];
			ATDiskPhysicalSectorInfo info;
			e.image->GetPhysicalSectorInfo(row.physicalIndex, info);
			ImGui::PushID(i);
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			char label[32];
			snprintf(label, sizeof label, "%u", row.virtualIndex + 1);
			if (ImGui::Selectable(label, i == e.selected, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)) {
				e.selected = i;
				if (ImGui::IsMouseDoubleClicked(0))
					e.ReadSector(i);
			}
			ImGui::TableNextColumn();
			ImGui::Text("%u", (unsigned)info.mPhysicalSize);
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(info.mbMFM ? "MFM" : "FM");
			ImGui::TableNextColumn();
			ImGui::Text("%.4f", info.mRotPos);
			ImGui::TableNextColumn();
			ImGui::Text("%02X", (unsigned)info.mFDCStatus);
			ImGui::PopID();
		}
	}
	ImGui::EndTable();
}

void RenderProperties(Editor& e) {
	if (e.rebuild || e.selected < 0 || e.selected >= (int)e.sectors.size())
		return;
	const auto& row = e.sectors[e.selected];
	ATDiskPhysicalSectorInfo info;
	e.image->GetPhysicalSectorInfo(row.physicalIndex, info);
	ImGui::Text("Sector %u  (%u bytes)", row.virtualIndex + 1, (unsigned)info.mPhysicalSize);
	uint8 status = info.mFDCStatus;
	float position = info.mRotPos;
	ImGui::SetNextItemWidth(90);
	const bool statusChanged = ImGui::InputScalar("FDC status", ImGuiDataType_U8, &status, nullptr, nullptr, "%02X",
		ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_EnterReturnsTrue);
	ImGui::SetNextItemWidth(90);
	const bool posChanged = ImGui::InputFloat("Rotational position", &position, 0, 0, "%.5f",
		ImGuiInputTextFlags_EnterReturnsTrue);
	if (info.mWeakDataOffset >= 0)
		ImGui::Text("Weak data offset %d", (int)info.mWeakDataOffset);
	if (statusChanged || posChanged) {
		const auto expected = info;
		info.mFDCStatus = status;
		if (std::isfinite(position))
			info.mRotPos = position - std::floor(position);
		vdrefptr<ATUIDiskEditorActionUpdatePSecInfos> action(new ATUIDiskEditorActionUpdatePSecInfos);
		action->mSectorEdits.push_back({row.virtualIndex, row.physicalIndex, info, expected});
		e.Apply(vdrefptr<ATUIDiskEditorAction>(action.get()));
	}
	ImGui::BeginDisabled(!info.mImageSize || !(info.mFDCStatus & 0x10));
	if (ImGui::Button("Edit sector data"))
		e.ReadSector(e.selected);
	ImGui::EndDisabled();
}

void RenderSectorData(Editor& e) {
	if (e.editData)
		ImGui::OpenPopup("Sector Editor");
	ImGui::SetNextWindowSize(ATUIFitDialogSize(ImVec2(670, 380)), ImGuiCond_Appearing);
	if (!ImGui::BeginPopupModal("Sector Editor"))
		return;
	if (!e.editData) {
		ImGui::CloseCurrentPopup();
	} else {
		ImGui::BeginChild("Bytes", ImVec2(0, -ImGui::GetFrameHeightWithSpacing()), ImGuiChildFlags_Borders,
			ImGuiWindowFlags_HorizontalScrollbar);
		ImGuiListClipper clipper;
		clipper.Begin((int)((e.data.size() + 15) / 16));
		while (clipper.Step()) {
			for (int line = clipper.DisplayStart; line < clipper.DisplayEnd; ++line) {
				ImGui::Text("%04X", line * 16);
				for (size_t i = (size_t)line * 16; i < e.data.size() && i < (size_t)(line + 1) * 16; ++i) {
					ImGui::SameLine();
					ImGui::PushID((int)i);
					ImGui::SetNextItemWidth(ImGui::GetFontSize() * 2.4f);
					char label[24];
					snprintf(label, sizeof label, "##Byte%zu", i);
					ImGui::InputScalar(label, ImGuiDataType_U8, &e.data[i], nullptr, nullptr,
						"%02X", ImGuiInputTextFlags_CharsHexadecimal);
					ImGui::PopID();
				}
			}
		}
		ImGui::EndChild();
		if (ImGui::Button("OK")) {
			e.editData = false;
			ImGui::CloseCurrentPopup();
			const uint32 physicalIndex = e.sectors[e.selected].physicalIndex;
			ATDiskPhysicalSectorInfo info;
			e.image->GetPhysicalSectorInfo(physicalIndex, info);
			vdrefptr<ATUIDiskEditorActionUpdatePSecData> action(new ATUIDiskEditorActionUpdatePSecData);
			action->mPhysIndex = physicalIndex;
			action->mFDCStatus = info.mFDCStatus;
			action->mOldSectorData.resize(e.data.size());
			action->mNewSectorData.assign(e.data.begin(), e.data.end());
			e.image->ReadPhysicalSector(physicalIndex, action->mOldSectorData.data(), (uint32)e.data.size());
			if (action->mOldSectorData.size() == action->mNewSectorData.size() &&
				!std::equal(action->mOldSectorData.begin(), action->mOldSectorData.end(), action->mNewSectorData.begin())) {
				try {
					e.Apply(vdrefptr<ATUIDiskEditorAction>(action.get()));
				} catch (const VDException& ex) {
					e.error = ex.c_str();
				}
			}
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel")) {
			e.editData = false;
			ImGui::CloseCurrentPopup();
		}
	}
	ImGui::EndPopup();
}

} // namespace

void ATUIRequestDiskEditor() {
	g_editor.open = true;
}

bool ATUIDiskEditorHasUnsavedChanges() {
	return g_editor.image && !g_editor.drive && g_editor.image->IsDirty();
}

void ATUIShutdownDiskEditor() {
	g_editor.SetImage(nullptr);
	g_editor.saveImage = nullptr;
	g_editor.saveDrive = nullptr;
	g_editor.open = false;
}

void ATUIRenderDiskEditor(ATSimulator& sim, SDL_Window *window) {
	auto& e = g_editor;
	if (!e.open)
		return;
	if (e.drive && e.drive->GetDiskImage() != e.image.get()) {
		auto *drive = e.drive;
		auto *image = vdpoly_cast<IATEditableDiskImage *>(drive->GetDiskImage());
		e.SetImage(image, image ? drive : nullptr);
	}
	ImGui::SetNextWindowSize(ATUIFitDialogSize(ImVec2(940, 630)), ImGuiCond_FirstUseEver);
	bool visible = true;
	const bool contents = ImGui::Begin("Disk Editor", &visible, ImGuiWindowFlags_MenuBar);
	FileAction action = !visible && !e.picker ? FileAction::CloseWindow : FileAction::None;
	if (!contents && action == FileAction::CloseWindow && !ATUIDiskEditorHasUnsavedChanges())
		ApplyFileAction(e, action, window);
	if (contents && e.open) {
		if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
			e.dragSector = -1;
		try {
			const bool networkLocked = ATNetplayGlue::IsSessionEngaged();
			const bool edit = e.image && !e.rebuild && !(e.drive && networkLocked);
			const bool canSelect = edit && e.selected >= 0;
			if (!edit) {
				e.editData = false;
				e.dragSector = -1;
			}
			bool save = false, saveAs = false, undo = false, redo = false;
			bool duplicate = false, remove = false, explore = false;
			if (ImGui::BeginMenuBar()) {
				if (ImGui::BeginMenu("File")) {
					if (ImGui::MenuItem("New...", "Ctrl+N", false, !e.picker))
						action = FileAction::New;
					if (ImGui::MenuItem("Open...", "Ctrl+O", false, !e.picker))
						action = FileAction::Open;
					if (ImGui::MenuItem("Open Mounted Image...", "Ctrl+Shift+O", false, !e.picker && !networkLocked))
						action = FileAction::Mounted;
					save = ImGui::MenuItem("Save", "Ctrl+S", false, edit && !e.picker);
					saveAs = ImGui::MenuItem("Save As...", "Ctrl+Shift+S", false, edit && !e.picker);
					ImGui::Separator();
					if (ImGui::MenuItem("Close", "Ctrl+W", false, e.image && !e.picker))
						action = FileAction::CloseImage;
					ImGui::EndMenu();
				}
				if (ImGui::BeginMenu("Edit")) {
					undo = ImGui::MenuItem("Undo", "Ctrl+Z", false, edit && e.historyPos > 0);
					redo = ImGui::MenuItem("Redo", "Ctrl+Y", false, edit && e.historyPos < e.history.size());
					ImGui::Separator();
					duplicate = ImGui::MenuItem("Duplicate", "Ctrl+D", false, canSelect);
					remove = ImGui::MenuItem("Delete", "Del", false, canSelect);
					ImGui::Separator();
					explore = ImGui::MenuItem("Explore...", "Ctrl+P", false, edit);
					ImGui::EndMenu();
				}
				if (ImGui::BeginMenu("View")) {
					ImGui::MenuItem("Show Sector Order Colors", nullptr, &e.orderColors);
					ImGui::MenuItem("Show Sector Error Colors", nullptr, &e.errorColors);
					ImGui::EndMenu();
				}
				ImGui::EndMenuBar();
			}
			if (!e.picker && !e.editData && !ImGui::GetIO().WantTextInput) {
				if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_N))
					action = FileAction::New;
				if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_O))
					action = FileAction::Open;
				if (!networkLocked && ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_O))
					action = FileAction::Mounted;
				if (e.image && ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_W))
					action = FileAction::CloseImage;
				if (edit) {
					save |= ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_S);
					saveAs |= ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_S);
					undo |= e.historyPos > 0 && ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Z);
					redo |= e.historyPos < e.history.size() && ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Y);
					duplicate |= canSelect && ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_D);
					remove |= canSelect && ImGui::Shortcut(ImGuiKey_Delete);
					explore |= ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_P);
				}
			}
			if (undo) {
				e.Execute(e.history[e.historyPos - 1]);
				--e.historyPos;
			}
			if (redo) {
				e.Execute(e.history[e.historyPos]);
				++e.historyPos;
			}
			if (duplicate || remove)
				EditSectorCount(e, duplicate);
			if (explore)
				ATUIOpenDiskExplorerForImage(e.image.get(), e.name.c_str(), e.drive, true, false);
			if (saveAs || (save && (!e.image->IsUpdatable() || (e.drive && !e.drive->IsDiskBacked()))))
				SaveAs(e, window);
			else if (save && e.drive)
				e.drive->SaveDisk();
			else if (save)
				e.image->Flush();
			if (action != FileAction::None) {
				if (ATUIDiskEditorHasUnsavedChanges() || (action == FileAction::New && e.drive && e.image->IsDirty()))
					e.confirm = action;
				else
					ApplyFileAction(e, action, window);
			}
			if (ImGui::BeginPopupModal("New Disk Image")) {
				const bool valid = ATUIRenderNewDiskFields(e.newDisk);
				ImGui::BeginDisabled(!valid);
				if (ImGui::Button("OK")) {
					ImGui::CloseCurrentPopup();
					try {
						vdrefptr<IATDiskImage> image;
						ATCreateDiskImage(e.newDisk.sectorCount, e.newDisk.sectorSize == 512 ? 0 : e.newDisk.bootSectorCount,
							e.newDisk.sectorSize, ~image);
						ATUIFormatNewDisk(*image, e.newDisk);
						if (e.drive) {
							if (networkLocked)
								throw VDException("Cannot replace a mounted disk during an online session.");
							e.drive->LoadDisk(nullptr, L"(New disk)", image.get());
							e.drive->SetWriteMode(kATMediaWriteMode_VRW);
						}
						e.SetImage(vdpoly_cast<IATEditableDiskImage *>(image.get()), e.drive);
					} catch (const VDException& ex) {
						e.error = ex.c_str();
					}
				}
				ImGui::EndDisabled();
				ImGui::SameLine();
				if (ImGui::Button("Cancel"))
					ImGui::CloseCurrentPopup();
				ImGui::EndPopup();
			}
			if (ImGui::BeginPopupModal("Select Mounted Disk Image")) {
				for (int i = 0; i < 15; ++i) {
					auto& drive = sim.GetDiskInterface(i);
					auto *image = vdpoly_cast<IATEditableDiskImage *>(drive.GetDiskImage());
					if (image) {
						char label[24];
						snprintf(label, sizeof label, "D%d:", i + 1);
						if (ImGui::Selectable(label)) {
							e.SetImage(image, &drive);
							ImGui::CloseCurrentPopup();
						}
					}
				}
				if (ImGui::Button("Cancel"))
					ImGui::CloseCurrentPopup();
				ImGui::EndPopup();
			}
			if (e.confirm != FileAction::None)
				ImGui::OpenPopup("Unsaved Disk Image");
			FileAction confirmed = FileAction::None;
			if (ImGui::BeginPopupModal("Unsaved Disk Image")) {
				ImGui::TextUnformatted("Discard unsaved disk image changes?");
				if (ImGui::Button("Discard")) {
					confirmed = e.confirm;
					e.confirm = FileAction::None;
					ImGui::CloseCurrentPopup();
				}
				ImGui::SameLine();
				if (ImGui::Button("Cancel")) {
					e.confirm = FileAction::None;
					ImGui::CloseCurrentPopup();
				}
				ImGui::EndPopup();
			}
			ApplyFileAction(e, confirmed, window);
			if (e.image) {
				ImGui::Text("%s%s", e.name.c_str(), e.image->IsDirty() ? " *" : "");
				static constexpr const char *kViewNames[] = {"Disk view", "Linear view", "Grid view", "Table view"};
				if (ImGui::Button(kViewNames[e.view], ImVec2(145, 0)))
					ImGui::OpenPopup("View modes");
				if (ImGui::BeginPopup("View modes")) {
					for (int i = 0; i < (int)std::size(kViewNames); ++i) {
						if (ImGui::Selectable(kViewNames[i], e.view == i))
							e.view = i;
					}
					ImGui::EndPopup();
				}
				ImGui::SameLine();
				ImGui::SetNextItemWidth(145);
				ImGui::Combo("Tool", &e.tool, "Select\0Shift\0Spread\0Skew\0");
				ImGui::SameLine();
				ImGui::SetNextItemWidth(145);
				ImGui::Combo("Scope", &e.scope, "Single sector\0Rest of track\0Entire track\0Rest of disk\0Entire disk\0");
				ImGui::BeginDisabled(e.drive && networkLocked);
				if (ImGui::BeginChild("Properties", ImVec2(215, 0), ImGuiChildFlags_Borders)) {
					try {
						RenderProperties(e);
					} catch (const VDException& ex) {
						e.error = ex.c_str();
					}
				}
				ImGui::EndChild();
				ImGui::SameLine();
				if (ImGui::BeginChild("DiskLayout")) {
					try {
						RenderSectors(e);
					} catch (const VDException& ex) {
						e.error = ex.c_str();
					}
				}
				ImGui::EndChild();
				ImGui::EndDisabled();
				RenderSectorData(e);
			}
		} catch (const VDException& ex) {
			e.error = ex.c_str();
		}
		if (!e.error.empty())
			ImGui::OpenPopup("Disk Editor Error");
		if (ImGui::BeginPopupModal("Disk Editor Error", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
			ImGui::TextWrapped("%s", e.error.c_str());
			if (ImGui::Button("OK")) {
				e.error.clear();
				ImGui::CloseCurrentPopup();
			}
			ImGui::EndPopup();
		}
	}
	ImGui::End();
}
