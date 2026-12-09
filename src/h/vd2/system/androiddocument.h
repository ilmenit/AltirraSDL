#ifndef f_VD2_SYSTEM_ANDROIDDOCUMENT_H
#define f_VD2_SYSTEM_ANDROIDDOCUMENT_H

#include <cwchar>
#include <vd2/system/VDString.h>

inline bool VDIsAndroidDocumentPath(const wchar_t *path) {
	return path && !wcsncmp(path, L"androiddoc://", 13);
}

// Android document references carry both the original provider URI and a
// filename. The filename is for presentation and format detection only.
VDStringA VDAndroidDocumentReference(const char *uri);
int VDOpenAndroidDocument(const char *path);
sint64 VDGetAndroidDocumentSize(const wchar_t *path);
bool VDIsLegacyAndroidMediaCopy(const wchar_t *path);

#endif
