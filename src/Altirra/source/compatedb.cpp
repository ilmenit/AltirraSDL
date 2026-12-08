//	Altirra - Atari 800/800XL/5200 emulator
//	Copyright (C) 2009-2016 Avery Lee
//
//	This program is free software; you can redistribute it and/or modify
//	it under the terms of the GNU General Public License as published by
//	the Free Software Foundation; either version 2 of the License, or
//	(at your option) any later version.
//
//	This program is distributed in the hope that it will be useful,
//	but WITHOUT ANY WARRANTY; without even the implied warranty of
//	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//	GNU General Public License for more details.
//
//	You should have received a copy of the GNU General Public License
//	along with this program; if not, write to the Free Software
//	Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.

#include "stdafx.h"
#include <set>
#include <unordered_map>
#include <vd2/system/binary.h>
#include <vd2/system/error.h>
#include <vd2/system/file.h>
#include <vd2/system/linearalloc.h>
#include <vd2/vdjson/jsonvalue.h>
#include <vd2/vdjson/jsonoutput.h>
#include <vd2/vdjson/jsonwriter.h>
#include <vd2/vdjson/jsonreader.h>
#include <at/atcore/checksum.h>
#include "compatdb.h"
#include "compatedb.h"

VDStringW ATCompatEDBAliasRule::ToDisplayString() const {
	VDStringW s;
	bool appendHash256 = false;

	switch(mRuleType) {
		case kATCompatRuleType_CartChecksum:
			s.sprintf(L"Cartridge:[%016llX]", (unsigned long long)mValue[0]);
			break;

		case kATCompatRuleType_DiskChecksum:
			s.sprintf(L"Disk:[%016llX]", (unsigned long long)mValue[0]);
			break;

		case kATCompatRuleType_DOSBootChecksum:
			s.sprintf(L"Disk DOS:[%016llX]", (unsigned long long)mValue[0]);
			break;

		case kATCompatRuleType_ExeChecksum:
			s.sprintf(L"Exe:[%016llX]", (unsigned long long)mValue[0]);
			break;

		case kATCompatRuleType_CartFileSHA256:
			s = L"Cartridge File SHA256";
			appendHash256 = true;
			break;

		case kATCompatRuleType_DiskFileSHA256:
			s = L"Disk File SHA256";
			appendHash256 = true;
			break;

		case kATCompatRuleType_DOSBootFileSHA256:
			s = L"Disk DOS File SHA256";
			appendHash256 = true;
			break;

		case kATCompatRuleType_ExeFileSHA256:
			s = L"Exe File SHA256";
			appendHash256 = true;
			break;

		case kATCompatRuleType_TapeFileSHA256:
			s = L"Tape File SHA256";
			appendHash256 = true;
			break;
	}

	if (appendHash256) {
		s += L": [";

		for(uint64 v : mValue)
			s.append_sprintf(L"%016llX", (unsigned long long)VDFromBE64(v));

		s += L"]";
	}

	return s;
}

///////////////////////////////////////////////////////////////////////////

VDStringW ATCompatEDBSourcedAliasRule::ToDisplayString() const {
	VDStringW s;

	s += L'[';
	s += mSource;
	s += L"] ";
	s += mRule.ToDisplayString();
	return s;
}

///////////////////////////////////////////////////////////////////////////

void ATLoadCompatEDB(const wchar_t *path, ATCompatEDB& edb) {
	VDJSONDocument doc;

	{
		VDFile f(path);
		auto size = f.size();
		if (size > 500*1024*1024)
			throw MyError("Compatibility database is too large: %llu bytes.", (unsigned long long)size);

		uint32 size32 = (uint32)size;
		vdblock<char> data(size32);
		f.read(data.data(), (sint32)size32);

		VDJSONReader reader;
		reader.Parse(data.data(), size32, doc);
	}

	edb.mTitleTable.Clear();
	edb.mTagTable.clear();

	try {
		const auto& rootNode = doc.Root();
		if (!rootNode.IsObject())
			throw VDParseException();

		if (wcscmp(rootNode[".type"].AsString(), L"compatdb"))
			throw VDParseException();

		// load tags
		for(const auto& tagNode : rootNode.GetRequiredArray("tags")) {
			tagNode.RequireObject();

			const wchar_t *keyStr = tagNode.GetRequiredString("key");
			for(const wchar_t *p = keyStr; *p; ++p) {
				wchar_t c = *p;

				if (c < 32 || c > 127)
					throw VDParseException();
			}

			VDStringA key = VDTextWToA(keyStr);

			auto r = edb.mTagTable.insert(key);
			if (!r.second)
				throw VDParseException();

			ATCompatEDBTag& tag = r.first->second;;
			tag.mKey = key;
			tag.mDisplayName = tagNode.GetRequiredString("displayname");
		}

		// load titles
		for(const auto& titleNode : rootNode.GetRequiredArray("titles")) {
			auto *title = edb.mTitleTable.Create();
			title->mName = titleNode.GetRequiredString("name");

			for(const auto& aliasNode : titleNode.GetRequiredArray("aliases")) {
				aliasNode.RequireObject();

				title->mAliases.push_back();
				ATCompatEDBAlias& alias = title->mAliases.back();

				for(const auto& ruleNode : aliasNode.GetRequiredArray("rules")) {
					auto& rule = alias.mRules.push_back();

					const wchar_t *typeStr = ruleNode.GetRequiredString("type");
					const VDStringSpanW typeSpan { typeStr };

					if (typeSpan == L"cart")
						rule.mRuleType = kATCompatRuleType_CartChecksum;
					else if (typeSpan == L"disk")
						rule.mRuleType = kATCompatRuleType_DiskChecksum;
					else if (typeSpan == L"dosboot")
						rule.mRuleType = kATCompatRuleType_DOSBootChecksum;
					else if (typeSpan == L"exe")
						rule.mRuleType = kATCompatRuleType_ExeChecksum;
					else if (typeSpan == L"cartfilesha256")
						rule.mRuleType = kATCompatRuleType_CartFileSHA256;
					else if (typeSpan == L"diskfilesha256")
						rule.mRuleType = kATCompatRuleType_DiskFileSHA256;
					else if (typeSpan == L"dosbootfilesha256")
						rule.mRuleType = kATCompatRuleType_DOSBootFileSHA256;
					else if (typeSpan == L"exefilesha256")
						rule.mRuleType = kATCompatRuleType_ExeFileSHA256;
					else if (typeSpan == L"tapefilesha256")
						rule.mRuleType = kATCompatRuleType_TapeFileSHA256;
					else
						throw VDParseException("Unsupported alias rule type: %ls", typeStr);

					const wchar_t *valueStr = ruleNode.GetRequiredString("value");

					wchar_t c;
					unsigned long long v[4] {};

					if (ATCompatIsLargeRuleType(rule.mRuleType)) {
						if (4 != swscanf(valueStr, L"%16llx%16llx%16llx%16llx%lc", &v[0], &v[1], &v[2], &v[3], &c))
							throw VDParseException();
					} else {
						if (1 != swscanf(valueStr, L"%llx%lc", &v[0], &c))
							throw VDParseException();
					}

					for(int i=0; i<4; ++i) {
						rule.mValue[i] = VDToBE64((uint64)v[i]);
					}
				}
			}

			for(const auto& tagNode : titleNode.GetRequiredArray("tags")) {
				ATCompatEDBTagRef tagEntry;

				if (tagNode.IsObject()) {
					const auto& tagObjTagNode = tagNode["tag"];
					tagObjTagNode.RequireString();

					tagEntry.mTagName = VDTextWToU8(VDStringSpanW(tagObjTagNode.AsString()));

					const auto& tagObjDescNode = tagNode["desc"];
					if (tagObjDescNode.IsValid()) {
						tagObjDescNode.RequireString();

						tagEntry.mExtendedDescription = tagObjDescNode.AsString();
					}
				} else {
					tagNode.RequireString();

					tagEntry.mTagName = VDTextWToU8(VDStringSpanW(tagNode.AsString()));
				}

				if (edb.mTagTable.find(tagEntry.mTagName) == edb.mTagTable.end())
					throw VDParseException("Title '%ls' references unknown tag '%s'.", title->mName.c_str(), tagEntry.mTagName.c_str());

				title->mTagRefs.emplace_back(std::move(tagEntry));
			}
		}
	} catch(const VDParseException&) {
		throw VDException(L"\"%ls\" is not a valid compatibility database.", path);
	}
}

void ATSaveCompatEDB(const wchar_t *path, const ATCompatEDB& edb) {
	VDFileStream fs(path, nsVDFile::kWrite | nsVDFile::kDenyAll | nsVDFile::kCreateAlways);
	VDJSONStreamOutputSysLE streamWriter(fs);

	VDJSONWriter writer;

	writer.Begin(&streamWriter);
	writer.OpenObject();

	writer.WriteMemberName(L".type");
	writer.WriteString(L"compatdb");

	// write titles
	writer.WriteMemberName(L"titles");
	writer.OpenArray();

	VDStringW s;
	for(const auto *title : edb.mTitleTable) {
		writer.OpenObject();
		writer.WriteMemberName(L"name");
		writer.WriteString(title->mName.c_str());
		writer.WriteMemberName(L"aliases");
		writer.OpenArray();
		for(const auto& alias : title->mAliases) {
			writer.OpenObject();
			writer.WriteMemberName(L"rules");
			writer.OpenArray();
			for(auto&& rule : alias.mRules) {
				writer.OpenObject();
				writer.WriteMemberName(L"type");

				bool hash256 = false;

				switch(rule.mRuleType) {
					case kATCompatRuleType_CartChecksum:
						writer.WriteString(L"cart");
						break;
					case kATCompatRuleType_DiskChecksum:
						writer.WriteString(L"disk");
						break;
					case kATCompatRuleType_DOSBootChecksum:
						writer.WriteString(L"dosboot");
						break;
					case kATCompatRuleType_ExeChecksum:
						writer.WriteString(L"exe");
						break;
					case kATCompatRuleType_CartFileSHA256:
						writer.WriteString(L"cartfilesha256");
						hash256 = true;
						break;
					case kATCompatRuleType_DiskFileSHA256:
						writer.WriteString(L"diskfilesha256");
						hash256 = true;
						break;
					case kATCompatRuleType_DOSBootFileSHA256:
						writer.WriteString(L"dosbootfilesha256");
						hash256 = true;
						break;
					case kATCompatRuleType_ExeFileSHA256:
						writer.WriteString(L"exefilesha256");
						hash256 = true;
						break;
					case kATCompatRuleType_TapeFileSHA256:
						writer.WriteString(L"tapefilesha256");
						hash256 = true;
						break;
					default:
						writer.WriteNull();
						break;
				}
				writer.WriteMemberName(L"value");
				if (hash256) {
					s.clear();
					for(uint64 v : rule.mValue)
						s.append_sprintf(L"%016llX", VDFromBE64((unsigned long long)v));
				} else
					s.sprintf(L"%llX", (unsigned long long)rule.mValue[0]);
				writer.WriteString(s.c_str());
				writer.Close();
			}
			writer.Close();
			writer.Close();
		}
		writer.Close();
		writer.WriteMemberName(L"tags");
		writer.OpenArray();
		for(auto&& tagEntry : title->mTagRefs) {
			if (!tagEntry.mExtendedDescription.empty()) {
				writer.OpenObject();
				writer.WriteMemberName(L"tag");
				writer.WriteString(VDTextAToW(tagEntry.mTagName).c_str());
				writer.WriteMemberName(L"desc");
				writer.WriteString(tagEntry.mExtendedDescription.c_str());
				writer.Close();
			} else {
				writer.WriteString(VDTextAToW(tagEntry.mTagName).c_str());
			}
		}
		writer.Close();
		writer.Close();
	}
	writer.Close();

	// write tags
	writer.WriteMemberName(L"tags");
	writer.OpenArray();

	using TagEntry = decltype(edb.mTagTable)::value_type;
	vdfastvector<const TagEntry *> sortedTags;
	sortedTags.reserve(edb.mTagTable.size());

	for(const TagEntry& tagEntry : edb.mTagTable)
		sortedTags.emplace_back(&tagEntry);

	std::sort(sortedTags.begin(), sortedTags.end(),
		[](const TagEntry *x, const TagEntry *y) {
			return x->first < y->first;
		}
	);

	for(const auto *tagEntry : sortedTags) {
		writer.OpenObject();
		writer.WriteMemberName(L"key");
		writer.WriteString(VDTextAToW(tagEntry->second.mKey.c_str()).c_str());
		writer.WriteMemberName(L"displayname");
		writer.WriteString(tagEntry->second.mDisplayName.c_str());
		writer.Close();
	}

	writer.Close();

	writer.Close();
	writer.End();

	streamWriter.Flush();

	fs.close();
}

///////////////////////////////////////////////////////////////////////////

class ATSegmentBuilder {
public:
	uint32 AddSegment(uint32 alignment);

	uint32 GetLink(uint32 segmentIndex, uint32 segmentOffset) const {
		return (segmentIndex << 24) + segmentOffset;
	}

	uint32 GetNextLink(uint32 segmentIndex) const {
		return GetLink(segmentIndex, mSegments[segmentIndex - 1].mTotalSize);
	}

	void *Allocate(uint32 segmentIndex, size_t len);

	template<typename T>
	T *Allocate(uint32 segmentIndex) {
		static_assert(alignof(T) <= 4, "Alignment needs to be no greater than 4 for .res compatibility.");

		return (T *)Allocate(segmentIndex, sizeof(T));
	}

	template<typename T>
	T *AllocateArray(uint32 segmentIndex, size_t n) {
		static_assert(alignof(T) <= 4, "Alignment needs to be no greater than 4 for .res compatibility.");

		return (T *)Allocate(segmentIndex, sizeof(T) * n);
	}

	uint32 Store(uint32 segmentIndex, const void *src, size_t len);

	template<typename T>
	uint32 Store(uint32 segmentIndex, const T& v) {
		return Store(segmentIndex, &v, sizeof v);
	}

	sint32 LinkToOffset(uint32 link) const {
		return link ? mSegments[(link >> 24) - 1].mOffset + (link & 0xFFFFFF) : 1;
	}

	const void *GetSerializedSegment(uint32 segmentIndex) const {
		return (const char *)mpSerializedBase + mSegments[segmentIndex - 1].mOffset;
	}

	uint32 GetSegmentSize(uint32 segmentIndex) const {
		return mSegments[segmentIndex - 1].mTotalSize;
	}

	uint32 Layout(uint32 initialOffset);
	void Serialize(void *dst);

	void ConvertLinkToOffset(sint32& link);

private:
	VDLinearAllocator mLinearAlloc;

	struct Fragment {
		Fragment *mpNext;
		size_t mSize;
	};

	struct Segment {
		Fragment *mpLastFragment;
		uint32 mAlignment;
		uint32 mTotalSize;
		uint32 mOffset;
	};

	vdfastvector<Segment> mSegments;

	void *mpSerializedBase = nullptr;
	uint32 mSerializedLength = 0;
};

uint32 ATSegmentBuilder::AddSegment(uint32 alignment) {
	mSegments.push_back({nullptr, alignment, 0, 0});

	return (uint32)mSegments.size();
}

void *ATSegmentBuilder::Allocate(uint32 segmentIndex, size_t len) {
	Segment& s = mSegments[segmentIndex - 1];

	Fragment *f = (Fragment *)mLinearAlloc.Allocate(sizeof(Fragment) + len);

	f->mpNext = s.mpLastFragment;
	s.mpLastFragment = f;
	s.mTotalSize += len;
	f->mSize = len;

	memset(f + 1, 0, len);

	return f + 1;
}

uint32 ATSegmentBuilder::Store(uint32 segmentIndex, const void *src, size_t len) {
	uint32 link = GetNextLink(segmentIndex);
	void *dst = Allocate(segmentIndex, len);

	memcpy(dst, src, len);

	return link;
}

uint32 ATSegmentBuilder::Layout(uint32 initialOffset) {
	uint32 offset = initialOffset;

	for(auto& seg : mSegments) {
		seg.mOffset = (offset + seg.mAlignment - 1) & ((uint32)0 - seg.mAlignment);
		offset += seg.mTotalSize;
	}

	mSerializedLength = offset;
	return offset;
}

void ATSegmentBuilder::Serialize(void *dst) {
	mpSerializedBase = dst;

	memset(dst, 0, mSerializedLength);

	for(const Segment& seg : mSegments) {
		char *dst2 = (char *)dst + seg.mOffset + seg.mTotalSize;

		for(auto *p = seg.mpLastFragment; p; p = p->mpNext) {
			dst2 -= p->mSize;
			memcpy(dst2, p + 1, p->mSize);
		}
	}
}

void ATSegmentBuilder::ConvertLinkToOffset(sint32& link) {
	if (link == 0) {
		link = 1;
	} else {
		uint32 targetOffset = LinkToOffset((uint32)link);
		uint32 selfOffset = (uint32)((const char *)&link - (const char *)mpSerializedBase);
		link = (sint32)(targetOffset - selfOffset);
	}
}

void ATCompileCompatEDB(vdblock<char>& dst, const ATCompatEDB& edb) {
	ATSegmentBuilder builder;

	// allocate segments for various tables
	const uint32 segRuleSets = builder.AddSegment(alignof(ATCompatDBRuleSet));
	const uint32 segRules = builder.AddSegment(alignof(ATCompatDBRule));
	const uint32 segTitles = builder.AddSegment(alignof(ATCompatDBTitle));
	const uint32 segAliases = builder.AddSegment(alignof(ATCompatDBAlias));
	const uint32 segTags = builder.AddSegment(alignof(ATCompatDBTag));
	const uint32 segTagRefs = builder.AddSegment(alignof(ATCompatDBTagRef));
	const uint32 segLargeRuleBlobs = builder.AddSegment(alignof(uint32));
	const uint32 segText = builder.AddSegment(1);

	// build lists of used aliases and tags
	vdfastvector<const ATCompatEDBAlias *> usedAliases;
	vdfastvector<const ATCompatEDBTag *> usedTags;
	std::unordered_map<VDStringA, uint32, vdhash<VDStringA>, vdstringpred> tagLookup;

	{
		uint32 numTags = 0;
		uint32 titleId = 0;

		for(const auto *srcTitle : edb.mTitleTable) {
			for(const auto& alias : srcTitle->mAliases) {
				usedAliases.push_back(&alias);

				builder.Store(segAliases, ATCompatDBAlias { (uint32)alias.mRules.size(), titleId } );
			}

			for(const auto& tag : srcTitle->mTagRefs) {
				if (tagLookup.emplace(tag.mTagName, numTags).second) {
					++numTags;
					usedTags.push_back(&edb.mTagTable.find(tag.mTagName)->second);
				}
			}

			++titleId;
		}
	}

	// build list of rule types and all large rule blobs
	std::set<uint32> ruleTypes;
	vdfastvector<const uint64 *> largeRuleBlobs;

	for(const auto *alias : usedAliases) {
		for(const auto& rule : alias->mRules) {
			ruleTypes.insert(rule.mRuleType);

			if (ATCompatIsLargeRuleType(rule.mRuleType))
				largeRuleBlobs.push_back(&rule.mValue[0]);
		}
	}

	// distill sorted unique list of large rule blobs
	const auto largeRuleBlobPred = [](const uint64 *p, const uint64 *q) -> bool {
			if (p[0] != q[0]) return VDFromBEU64(p[0]) < VDFromBEU64(q[0]);
			if (p[1] != q[1]) return VDFromBEU64(p[1]) < VDFromBEU64(q[1]);
			if (p[2] != q[2]) return VDFromBEU64(p[2]) < VDFromBEU64(q[2]);
			if (p[3] != q[3]) return VDFromBEU64(p[3]) < VDFromBEU64(q[3]);
			return false;
		};

	std::sort(largeRuleBlobs.begin(), largeRuleBlobs.end(), largeRuleBlobPred);

	// process each rule type
	vdfastvector<ATCompatDBRule *> allRules;
	const uint32 numUsedAliases = (uint32)usedAliases.size();

	for(const uint32 ruleType : ruleTypes) {
		// compile inverted index for rules
		vdfastvector<ATCompatDBRule> rules;

		if (ATCompatIsLargeRuleType((ATCompatRuleType)ruleType)) {
			for(uint32 i = 0; i < numUsedAliases; ++i) {
				for(const auto& rule : usedAliases[i]->mRules) {
					if (rule.mRuleType == ruleType) {
						const uint32 index = (uint32)(std::lower_bound(largeRuleBlobs.begin(), largeRuleBlobs.end(), &rule.mValue[0], largeRuleBlobPred) - largeRuleBlobs.begin());
						const uint32 offset = index * 32;

						rules.push_back( { offset, 0, i } );
					}
				}
			}
		} else {
			for(uint32 i = 0; i < numUsedAliases; ++i) {
				for(const auto& rule : usedAliases[i]->mRules) {
					if (rule.mRuleType == ruleType)
						rules.push_back( { (uint32)rule.mValue[0], (uint32)(rule.mValue[0] >> 32), i } );
				}
			}
		}

		// sort rules for binary search
		std::sort(rules.begin(), rules.end(),
			[](const auto& x, const auto& y) {
				return (((uint64)x.mValueHi << 32) + x.mValueLo) < (((uint64)y.mValueHi << 32) + y.mValueLo);
			}
		);

		// add entry for rule set
		ATCompatDBRuleSet *ruleSet = builder.Allocate<ATCompatDBRuleSet>(segRuleSets);
		const uint32 numRules = (uint32)rules.size();

		ruleSet->mRuleType = ruleType;
		ruleSet->mRules.mOffset = (sint32)builder.GetNextLink(segRules);
		ruleSet->mRules.mSize = numRules;

		// load into builder
		ATCompatDBRule *finalRules = builder.AllocateArray<ATCompatDBRule>(segRules, numRules);

		allRules.reserve(allRules.size() + numRules);
		for(uint32 i=0; i<numRules; ++i)
			allRules.push_back(finalRules + i);

		std::copy(rules.begin(), rules.end(), finalRules);
	}

	// create circular linked lists for all rules in each alias, across all rule types
	{
		vdfastvector<sint32> aliasRuleTails(numUsedAliases, -1);
		const uint32 numRules = (uint32)allRules.size();

		for(uint32 i=0; i<numRules; ++i) {
			auto& rule = *allRules[i];
			sint32& tail = aliasRuleTails[rule.mAliasId];

			if (tail < 0)
				rule.mNextRuleId = i;
			else {
				rule.mNextRuleId = allRules[tail]->mNextRuleId;
				allRules[tail]->mNextRuleId = i;
			}

			tail = (sint32)i;
		}
	}

	// process titles
	struct VecHash {
		size_t operator()(const vdvector<ATCompatEDBTagRef> *p) const {
			size_t hash = p->size();
			vdhash<VDStringA> hs;
			vdhash<VDStringW> hs2;

			for(const auto& v : *p) {
				hash = (hash * 33) + hs(v.mTagName);
				hash = (hash * 33) + hs2(v.mExtendedDescription);
			}

			return hash;
		}
	};

	struct VecEq {
		bool operator()(const vdvector<ATCompatEDBTagRef> *x, const vdvector<ATCompatEDBTagRef> *y) const {
			if (x == y)
				return true;

			size_t n = x->size();

			if (y->size() != n)
				return false;

			for(size_t i=0; i<n; ++i) {
				const auto& tag1 = (*x)[i];
				const auto& tag2 = (*y)[i];

				if (tag1 != tag2)
					return false;
			}

			return true;
		}
	};

	// convert titles
	std::unordered_map<const vdvector<ATCompatEDBTagRef> *, uint32, VecHash, VecEq> tagListLookup;

	for(const auto *srcTitle : edb.mTitleTable) {
		auto *dstTitle = builder.Allocate<ATCompatDBTitle>(segTitles);

		VDStringA name8 = VDTextWToU8(srcTitle->mName);
		dstTitle->mName.mOffset = (sint32)builder.Store(segText, name8.c_str(), name8.size() + 1);

		// convert tag list
		auto r = tagListLookup.emplace(&srcTitle->mTagRefs, builder.GetNextLink(segTagRefs));
		const size_t numTags = srcTitle->mTagRefs.size();
		dstTitle->mTagRefs.mOffset = r.first->second;
		dstTitle->mTagRefs.mSize = (uint32)numTags;

		if (r.second) {
			// tag list is new -- encode
			ATCompatDBTagRef *newTagRefs = builder.AllocateArray<ATCompatDBTagRef>(segTagRefs, numTags);

			for(const ATCompatEDBTagRef& tagEntry : srcTitle->mTagRefs) {
				newTagRefs->mTagIndex = tagLookup.find(tagEntry.mTagName)->second;

				if (tagEntry.mExtendedDescription.empty())
					newTagRefs->mExtendedDescription.mOffset = 0;
				else {
					VDStringA desc8 = VDTextWToU8(tagEntry.mExtendedDescription);
					newTagRefs->mExtendedDescription.mOffset = (sint32)builder.Store(segText, desc8.c_str(), desc8.size() + 1);
				}

				++newTagRefs;
			}
		}
	}

	// process tags
	for(const auto *srcTag : usedTags) {
		auto *dstTag = builder.Allocate<ATCompatDBTag>(segTags);

		dstTag->mKey.mOffset = (sint32)builder.Store(segText, srcTag->mKey.c_str(), srcTag->mKey.size() + 1);
	}

	// process large rule blobs
	for(const uint64 *largeRuleBlob : largeRuleBlobs) {
		uint32 *dst = builder.AllocateArray<uint32>(segLargeRuleBlobs, 8);

		memcpy(dst, largeRuleBlob, 32);
	}

	// compute linear layout
	uint32 requiredSize = builder.Layout(sizeof(ATCompatDBHeader));

	dst.resize(requiredSize);

	void *base = dst.data();
	builder.Serialize(base);

	ATCompatDBHeader& hdr = *(ATCompatDBHeader *)base;
	memset(&hdr, 0, sizeof hdr);
	memcpy(hdr.mSignature, hdr.kSignature, sizeof hdr.mSignature);
	hdr.mVersion = 0x0300;
	hdr.mRuleSetTable.retarget(builder.GetSerializedSegment(segRuleSets));
	hdr.mRuleSetTable.mSize = builder.GetSegmentSize(segRuleSets) / sizeof(ATCompatDBRuleSet);
	hdr.mRuleTable.retarget(builder.GetSerializedSegment(segRules));
	hdr.mRuleTable.mSize = builder.GetSegmentSize(segRules) / sizeof(ATCompatDBRule);
	hdr.mAliasTable.retarget(builder.GetSerializedSegment(segAliases));
	hdr.mAliasTable.mSize = builder.GetSegmentSize(segAliases) / sizeof(ATCompatDBAlias);
	hdr.mTitleTable.retarget(builder.GetSerializedSegment(segTitles));
	hdr.mTitleTable.mSize = builder.GetSegmentSize(segTitles) / sizeof(ATCompatDBTitle);
	hdr.mTagTable.retarget(builder.GetSerializedSegment(segTags));
	hdr.mTagTable.mSize = builder.GetSegmentSize(segTags) / sizeof(ATCompatDBTag);
	hdr.mTagRefTable.retarget(builder.GetSerializedSegment(segTagRefs));
	hdr.mTagRefTable.mSize = builder.GetSegmentSize(segTagRefs) / sizeof(ATCompatDBTagRef);
	hdr.mCharTable.retarget(builder.GetSerializedSegment(segText));
	hdr.mCharTable.mSize = builder.GetSegmentSize(segText);
	hdr.mLargeRuleDataTable.retarget(builder.GetSerializedSegment(segLargeRuleBlobs));
	hdr.mLargeRuleDataTable.mSize = builder.GetSegmentSize(segLargeRuleBlobs) / sizeof(uint32);

	// convert links to offsets
	for(auto& ruleSet : hdr.mRuleSetTable)
		builder.ConvertLinkToOffset(ruleSet.mRules.mOffset);

	for(auto& title : hdr.mTitleTable) {
		builder.ConvertLinkToOffset(title.mName.mOffset);
		builder.ConvertLinkToOffset(title.mTagRefs.mOffset);
	}

	for(auto& tag : hdr.mTagTable) {
		builder.ConvertLinkToOffset(tag.mKey.mOffset);
	}

	for(auto& tagRef : hdr.mTagRefTable) {
		builder.ConvertLinkToOffset(tagRef.mExtendedDescription.mOffset);
	}

	VDASSERT(hdr.Validate(requiredSize));
}
