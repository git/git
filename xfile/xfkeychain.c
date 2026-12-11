/* SPDX-License-Identifier: GPL-2.0-only */
#include "xfkeychain.h"

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <Security/SecBase.h>
#include <Security/SecItem.h>
#include <stdio.h>
#include <string.h>

/* Standard user-context command-line Git targets the macOS file-based
 * keychain. This uses neither a shared access group nor iCloud sync. */
static CFMutableDictionaryRef item_query(const char *account)
{
	CFStringRef account_name;
	CFMutableDictionaryRef query;

	account_name = CFStringCreateWithCString(kCFAllocatorDefault, account,
						kCFStringEncodingASCII);
	if (!account_name)
		return NULL;
	query = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
					  &kCFTypeDictionaryKeyCallBacks,
					  &kCFTypeDictionaryValueCallBacks);
	if (query) {
		CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
		CFDictionarySetValue(query, kSecAttrService, CFSTR("org.git-scm.xfile.wrap.v1"));
		CFDictionarySetValue(query, kSecAttrAccount, account_name);
	}
	CFRelease(account_name);
	return query;
}

int xk_supported(void)
{
	return 1;
}

static void keychain_error(const char *operation, OSStatus status)
{
	fprintf(stderr, "xfile: macOS Keychain could not %s the device wrapping key (OSStatus %ld). "
		"Check the current user's default keychain and Git's access to it.\n",
		operation, (long)status);
}

enum xk_result xk_read(const char *account, unsigned char key[32])
{
	CFMutableDictionaryRef query = item_query(account);
	CFTypeRef object = NULL;
	OSStatus status;
	enum xk_result result = XK_DENIED;

	if (!query)
		return result;
	CFDictionarySetValue(query, kSecReturnData, kCFBooleanTrue);
	CFDictionarySetValue(query, kSecMatchLimit, kSecMatchLimitOne);
	status = SecItemCopyMatching(query, &object);
	if (status == errSecItemNotFound)
		result = XK_ABSENT;
	else if (status == errSecSuccess && object &&
		 CFGetTypeID(object) == CFDataGetTypeID() &&
		 CFDataGetLength((CFDataRef)object) == 32) {
		CFDataGetBytes((CFDataRef)object, CFRangeMake(0, 32), key);
		result = XK_OK;
	} else if (status != errSecSuccess)
		keychain_error("read", status);
	else
		fputs("xfile: the XFile Keychain item has an invalid format.\n", stderr);
	if (object)
		CFRelease(object);
	CFRelease(query);
	return result;
}

enum xk_result xk_add(const char *account, const unsigned char key[32])
{
	CFMutableDictionaryRef query = item_query(account);
	CFDataRef value;
	OSStatus status;

	if (!query)
		return XK_DENIED;
	value = CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, key, 32, kCFAllocatorNull);
	if (!value) {
		CFRelease(query);
		return XK_DENIED;
	}
	CFDictionarySetValue(query, kSecAttrLabel, CFSTR("Git XFile device wrapping key"));
	CFDictionarySetValue(query, kSecValueData, value);
	status = SecItemAdd(query, NULL);
	CFRelease(query);
	CFRelease(value);
	if (status == errSecDuplicateItem)
		return XK_DUPLICATE;
	if (status != errSecSuccess)
		keychain_error("create", status);
	return status == errSecSuccess ? XK_OK : XK_DENIED;
}
#else
int xk_supported(void)
{
	return 0;
}
enum xk_result xk_read(const char *account, unsigned char key[32])
{
	(void)account;
	(void)key;
	return XK_DENIED;
}
enum xk_result xk_add(const char *account, const unsigned char key[32])
{
	(void)account;
	(void)key;
	return XK_DENIED;
}
#endif
