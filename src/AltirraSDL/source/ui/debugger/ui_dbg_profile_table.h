// Shared by the live Profile View and Performance Analyzer's CPU Profile.
#pragma once

#include <algorithm>
#include <imgui.h>
#include <vd2/system/vdtypes.h>

namespace ATUIProfileTable {

inline int Compare(uint64 a, uint64 b) {
	return (a > b) - (a < b);
}

// Compare fractions exactly and give blank (zero-denominator) cells a
// consistent position. Treating a blank as equal to every percentage
// would violate std::sort's strict weak ordering.
inline int CompareRate(uint32 a, uint32 n, uint32 b, uint32 m) {
	if (!n || !m)
		return (n != 0) - (m != 0);

	return Compare((uint64)a * m, (uint64)b * n);
}

template<class Row>
int CompareColumn(int column, const Row& a, const Row& b) {
	switch (column) {
		case 0: return Compare(a.mContext, b.mContext);
		case 1: return Compare(a.mAddress, b.mAddress);
		case 2: return Compare(a.mCalls, b.mCalls);
		case 3:
		case 5: return Compare(a.mCycles, b.mCycles);
		case 4:
		case 6: return Compare(a.mInsns, b.mInsns);
		case 7:
		case 8: return Compare(a.mUnhaltedCycles, b.mUnhaltedCycles);
		case 9:
			// DMA fraction is one minus the CPU fraction.
			return -CompareRate(a.mUnhaltedCycles, a.mCycles,
				b.mUnhaltedCycles, b.mCycles);
		case 10:
		case 12: {
			const int slot = (column - 10) / 2;
			return Compare(a.mCounters[slot], b.mCounters[slot]);
		}
		case 11:
		case 13: {
			const int slot = (column - 11) / 2;
			return CompareRate(a.mCounters[slot], a.mInsns,
				b.mCounters[slot], b.mInsns);
		}
		default: return 0;
	}
}

template<class Rows>
void Sort(Rows& rows, bool& pending) {
	// ImGui only marks a change of sort keys, not a new capture or range.
	auto *specs = ImGui::TableGetSortSpecs();
	if (!specs || !specs->SpecsCount || (!pending && !specs->SpecsDirty))
		return;

	const auto& key = specs->Specs[0];
	std::sort(rows.begin(), rows.end(), [&key](const auto& a, const auto& b) {
		const int cmp = CompareColumn(key.ColumnIndex, a, b);
		return key.SortDirection == ImGuiSortDirection_Ascending ? cmp < 0 : cmp > 0;
	});
	pending = false;
	specs->SpecsDirty = false;
}

}
