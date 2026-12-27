/* Run inside a disposable encrypt-enabled filesystem. No Android keys. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/fscrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>
#define main silex_ui_main
#include "../src/silex-ui.c"
#undef main

static void require(int ok, const char *operation) {
    if (!ok) {
        perror(operation);
        exit(1);
    }
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    int root = open(argv[1], O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    require(root >= 0, "open fixture mount");
    struct stat volume;
    require(fstat(root, &volume) == 0, "identify fixture device");
    require(mkdirat(root, "data", 0700) == 0, "create fixture directory");
    int directory = openat(root, "data", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    require(directory >= 0, "open fixture directory");

    const unsigned key_size = 64;
    struct fscrypt_add_key_arg *add = calloc(1, sizeof(*add) + key_size);
    require(add != NULL, "allocate test key");
    add->key_spec.type = FSCRYPT_KEY_SPEC_TYPE_IDENTIFIER;
    add->raw_size = key_size;
    require(getrandom(add->raw, key_size, 0) == key_size, "generate test key");
    require(ioctl(root, FS_IOC_ADD_ENCRYPTION_KEY, add) == 0, "load test key");
    explicit_bzero(add->raw, key_size);
    struct fscrypt_policy_v2 policy = {
        .version = FSCRYPT_POLICY_V2,
        .contents_encryption_mode = FSCRYPT_MODE_AES_256_XTS,
        .filenames_encryption_mode = FSCRYPT_MODE_AES_256_CTS,
    };
    memcpy(policy.master_key_identifier, add->key_spec.u.identifier, FSCRYPT_KEY_IDENTIFIER_SIZE);
    require(ioctl(directory, FS_IOC_SET_ENCRYPTION_POLICY, &policy) == 0, "apply fixture policy");
    struct fscrypt_get_key_status_arg status = { .key_spec = add->key_spec };
    require(ioctl(root, FS_IOC_GET_ENCRYPTION_KEY_STATUS, &status) == 0 &&
            status.status == FSCRYPT_KEY_STATUS_PRESENT, "test key present");
    require(!strcmp(ui_private_data_status(root, volume.st_dev), "Private apps: key loaded"),
            "UI recognizes private storage with loaded key");
    require(!silex_fscrypt_access_error(directory), "Files and ADB allow unlocked listing");
    const char marker[] = "silex test fixture";
    int file = openat(directory, "marker", O_CREAT | O_EXCL | O_RDWR, 0600);
    require(file >= 0 && write(file, marker, sizeof(marker)) == sizeof(marker), "write fixture");
    require(!silex_fscrypt_access_error(file), "ADB accepts unlocked file");
    char content[sizeof(marker)];
    require(pread(file, content, sizeof(content), 0) == sizeof(content) &&
            !memcmp(content, marker, sizeof(marker)), "read decrypted fixture");
    close(file);
    close(directory);

    struct fscrypt_remove_key_arg remove = { .key_spec = add->key_spec };
    require(ioctl(root, FS_IOC_REMOVE_ENCRYPTION_KEY, &remove) == 0, "remove test key");
    status = (struct fscrypt_get_key_status_arg){ .key_spec = add->key_spec };
    require(ioctl(root, FS_IOC_GET_ENCRYPTION_KEY_STATUS, &status) == 0 &&
            status.status == FSCRYPT_KEY_STATUS_ABSENT, "test key removed");
    require(!strcmp(ui_private_data_status(root, volume.st_dev), "Private apps: not decrypted"),
            "UI recognizes private storage with absent key");
    directory = openat(root, "data", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    require(directory >= 0, "reopen fixture directory");
    require(silex_fscrypt_access_error(directory) != NULL, "Files and ADB reject locked listing");
    file = openat(directory, "marker", O_RDONLY | O_CLOEXEC);
    require(file < 0 && (errno == ENOKEY || errno == ENOENT), "plaintext unavailable without key");
    close(directory);
    close(root);
    free(add);
    puts("PASS: fscrypt v2 key lifecycle, file access, UI status and shared listing guard");
    return 0;
}
