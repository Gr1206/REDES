#include <sys/stat.h>
#include <errno.h>
#include "inputValidation.h"

int checkUID(char* uid){
    int strsize = strlen(uid);
    if(strsize != UID_LEN) return 0; 

    for (int i = 0; i < strsize; i++){
        // Cast to unsigned to prevent undefined behaviour for bytes >= 128.
        if (!isdigit((unsigned char) uid[i]))
            return 0;
    }
    return 1; 
}

int checkPassword(char* password){
    int strsize = strlen(password);
    if(strsize != PWD_LEN) return 0;

    for (int i = 0; i < strsize; i++){
        // Cast to unsigned to prevent undefined behaviour for bytes >= 128.
        if (!isalnum((unsigned char) password[i]))
            return 0;
    }
    return 1; 
}

int checkPort(int port){
    if(port < PORT_MIN || port > PORT_MAX) return 0;
    return 1;
}

int checkChar(char c){
    // Cast to unsigned to prevent undefined behaviour for bytes >= 128.
    return isalnum((unsigned char) c) || c == '_' || c == '-';
}

int checkFilename(char* filename){
    int strsize = strlen(filename);
    int dot_extension_size = FILENAME_EXT_LEN + 1;

    // Filename to the left of the extension within protocol bounds (minimum 1 char).
    if (strsize > FILENAME_MAX_LEN || strsize < dot_extension_size + 1)
        return 0;

    // The dot must be placed right before the extension.
    if (filename[strsize - dot_extension_size] != '.') {
        return 0;
    }
    
    // Ensure the base name only has letters, digits, '_' or '-'.
    for (int char_index = 0; char_index < strsize - dot_extension_size; char_index++){
        if(!checkChar(filename[char_index])) {
            return 0;
        }   
    }

    // Ensure the extension only has alphanumeric characters.
    for (int i = strsize - FILENAME_EXT_LEN; i < strsize; i++){
        if(!isalnum((unsigned char)filename[i])) {
            return 0;
        }
    }
    return 1;
}

int checkLabel(char* label){
    int labelLen = strlen(label);
    if(labelLen < LABEL_MIN_LEN || labelLen > LABEL_MAX_LEN) 
        return 0;

    for (int charIndex = 0; charIndex < labelLen; charIndex++){
        if(!checkChar(label[charIndex])){
            return 0;
        }
    }
    return 1;
}

int checkFileSize(off_t size){
    if (size < 0 || size > (off_t)MAX_FILESIZE){
         return 0;
    }
    return 1;
}

int getLocalFileSize(const char *path, long *size) {
    struct stat fileInfo;

    if (stat(path, &fileInfo) != 0)
        return LOCAL_FILE_NOT_FOUND;
    if (!S_ISREG(fileInfo.st_mode))
        return LOCAL_FILE_NOT_REGULAR;
    if (!checkFileSize(fileInfo.st_size))
        return LOCAL_FILE_TOO_LARGE;

    *size = (long) fileInfo.st_size;
    return LOCAL_FILE_OK;
}

int checkPortStr(const char *s, int *port) {
    char *end;

    if (!isdigit((unsigned char) s[0]))
        return 0;

    errno = 0;
    long v = strtol(s, &end, 10);
    if (*end != '\0' || errno == ERANGE || v > PORT_MAX || !checkPort((int) v))
        return 0;

    *port = (int) v;
    return 1;
}