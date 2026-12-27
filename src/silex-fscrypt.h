#ifndef SILEX_FSCRYPT_H
#define SILEX_FSCRYPT_H
#include <errno.h>
#include <linux/fscrypt.h>
#include <string.h>
#include <sys/ioctl.h>

enum ui_encryption_status {
    UI_ENCRYPTION_NONE, UI_ENCRYPTION_PROBE_UNAVAILABLE,
    UI_ENCRYPTION_KEY_UNKNOWN, UI_ENCRYPTION_KEY_ABSENT,
    UI_ENCRYPTION_KEY_REMOVING, UI_ENCRYPTION_KEY_PRESENT,
};

static enum ui_encryption_status silex_inode_encryption(int fd) {
    struct fscrypt_get_policy_ex_arg policy = { .policy_size = sizeof(policy.policy) };
    if (ioctl(fd, FS_IOC_GET_ENCRYPTION_POLICY_EX, &policy) < 0) {
        if (errno == ENODATA) return UI_ENCRYPTION_NONE;
        if (errno == ENOKEY) return UI_ENCRYPTION_KEY_ABSENT;
        return UI_ENCRYPTION_PROBE_UNAVAILABLE;
    }
    struct fscrypt_get_key_status_arg key = {0};
    if (policy.policy.version == FSCRYPT_POLICY_V2 && policy.policy_size >= sizeof(policy.policy.v2)) {
        key.key_spec.type = FSCRYPT_KEY_SPEC_TYPE_IDENTIFIER;
        memcpy(key.key_spec.u.identifier, policy.policy.v2.master_key_identifier,
               sizeof(key.key_spec.u.identifier));
    } else if (policy.policy.version == FSCRYPT_POLICY_V1 && policy.policy_size >= sizeof(policy.policy.v1)) {
        key.key_spec.type = FSCRYPT_KEY_SPEC_TYPE_DESCRIPTOR;
        memcpy(key.key_spec.u.descriptor, policy.policy.v1.master_key_descriptor,
               sizeof(key.key_spec.u.descriptor));
    } else {
        return UI_ENCRYPTION_KEY_UNKNOWN;
    }
    if (ioctl(fd, FS_IOC_GET_ENCRYPTION_KEY_STATUS, &key) < 0)
        return UI_ENCRYPTION_KEY_UNKNOWN;
    if (key.status == FSCRYPT_KEY_STATUS_PRESENT) return UI_ENCRYPTION_KEY_PRESENT;
    if (key.status == FSCRYPT_KEY_STATUS_INCOMPLETELY_REMOVED) return UI_ENCRYPTION_KEY_REMOVING;
    /* The filesystem keyring cannot report legacy process keyring keys. */
    if (key.status == FSCRYPT_KEY_STATUS_ABSENT && policy.policy.version == FSCRYPT_POLICY_V2)
        return UI_ENCRYPTION_KEY_ABSENT;
    return UI_ENCRYPTION_KEY_UNKNOWN;
}

static const char *silex_fscrypt_access_error(int fd) {
    switch (silex_inode_encryption(fd)) {
    case UI_ENCRYPTION_KEY_ABSENT:
    case UI_ENCRYPTION_KEY_REMOVING:
        return "Encrypted data: unlock required";
    case UI_ENCRYPTION_KEY_UNKNOWN:
        return "Encrypted data: key status unavailable";
    default:
        return NULL;
    }
}
#endif
