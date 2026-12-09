#include <stdafx.h>
#include <SDL3/SDL.h>
#include <jni.h>
#include <cstring>
#include <string>
#include <string_view>
#include <vd2/system/androiddocument.h>
#include <vd2/system/text.h>

namespace {

class DocumentCall {
public:
	explicit DocumentCall(const char *argument) {
		mpEnv = static_cast<JNIEnv *>(SDL_GetAndroidJNIEnv());
		if (!mpEnv || mpEnv->PushLocalFrame(8) < 0)
			return;
		mbFrame = true;
		mActivity = static_cast<jobject>(SDL_GetAndroidActivity());
		if (!mActivity || mpEnv->ExceptionCheck())
			return;
		mClass = mpEnv->GetObjectClass(mActivity);
		const auto length = (jsize)strlen(argument);
		if (!mClass || mpEnv->ExceptionCheck())
			return;
		mArgument = mpEnv->NewByteArray(length);
		if (mArgument && length)
			mpEnv->SetByteArrayRegion(mArgument, 0, length,
				reinterpret_cast<const jbyte *>(argument));
	}

	~DocumentCall() {
		if (mpEnv && mpEnv->ExceptionCheck())
			mpEnv->ExceptionClear();
		if (mbFrame)
			mpEnv->PopLocalFrame(nullptr);
	}

	jmethodID Find(const char *name, const char *signature) const {
		if (!mArgument || mpEnv->ExceptionCheck())
			return nullptr;
		return mpEnv->GetMethodID(mClass, name, signature);
	}

	JNIEnv *mpEnv = nullptr;
	jobject mActivity = nullptr;
	jbyteArray mArgument = nullptr;

private:
	jclass mClass = nullptr;
	bool mbFrame = false;
};

} // namespace

VDStringA VDAndroidDocumentReference(const char *uri) {
	DocumentCall call(uri);
	const auto method = call.Find("documentReference", "([B)[B");
	if (!method)
		return {};

	auto result = static_cast<jbyteArray>(call.mpEnv->CallObjectMethod(
		call.mActivity, method, call.mArgument));
	if (call.mpEnv->ExceptionCheck() || !result)
		return {};

	const jsize length = call.mpEnv->GetArrayLength(result);
	std::string path(length, '\0');
	if (length)
		call.mpEnv->GetByteArrayRegion(result, 0, length,
			reinterpret_cast<jbyte *>(path.data()));
	if (call.mpEnv->ExceptionCheck())
		return {};
	return VDStringA(path.data(), path.size());
}

int VDOpenAndroidDocument(const char *path) {
	DocumentCall call(path);
	const auto method = call.Find("openDocument", "([B)I");
	if (!method)
		return -1;
	const int fd = call.mpEnv->CallIntMethod(call.mActivity, method, call.mArgument);
	return call.mpEnv->ExceptionCheck() ? -1 : fd;
}

sint64 VDGetAndroidDocumentSize(const wchar_t *path) {
	const VDStringA utf8 = VDTextWToU8(path, -1);
	DocumentCall call(utf8.c_str());
	const auto method = call.Find("documentSize", "([B)J");
	if (!method)
		return -3;
	const auto size = call.mpEnv->CallLongMethod(call.mActivity, method, call.mArgument);
	return call.mpEnv->ExceptionCheck() ? -3 : size;
}

bool VDIsLegacyAndroidMediaCopy(const wchar_t *path) {
	const char *storage = SDL_GetAndroidInternalStoragePath();
	if (!storage || !path)
		return false;
	const VDStringA utf8 = VDTextWToU8(path, -1);
	const std::string_view root(storage);
	const std::string_view file(utf8.c_str(), utf8.size());
	if (!root.ends_with("/files"))
		return false;
	const auto app = root.substr(0, root.size() - strlen("/files"));
	constexpr std::string_view legacy = "/no_backup/opened-media/";
	if (file.starts_with(app) && file.substr(app.size()).starts_with(legacy))
		return true;

	// Android uses both /data/data and /data/user/0 for the owner.
	constexpr std::string_view owner = "/data/user/0/";
	constexpr std::string_view alias = "/data/data/";
	const auto actual = app.starts_with(owner) ? owner : alias;
	const auto alternate = app.starts_with(owner) ? alias : owner;
	if (!app.starts_with(actual) || !file.starts_with(alternate))
		return false;
	const auto package = app.substr(actual.size());
	const auto relative = file.substr(alternate.size());
	return relative.starts_with(package)
		&& relative.substr(package.size()).starts_with(legacy);
}
