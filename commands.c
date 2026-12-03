#include <arpa/inet.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "commands.h"
#include "udp.h"
#include "tcp.h"
#include "inputHandlers.h"
#include "inputValidation.h"
#include "peer_client.h"
#include "protocol.h"

#define LOGIN_EXPECTED_REPLY_CODE       "RLI"
#define LOGOUT_EXPECTED_REPLY_CODE      "RLO"
#define UNREGISTER_EXPECTED_REPLY_CODE  "RUR"
#define PUBLISH_EXPECTED_REPLY_CODE     "RPB"
#define REMOVE_EXPECTED_REPLY_CODE      "RRM"
#define LIST_EXPECTED_REPLY_CODE        "RLS"
#define VERSIONS_EXPECTED_REPLY_CODE    "RVR"
#define WHERE_EXPECTED_REPLY_CODE       "RWH"

#define STATUS_OK               "OK"
#define STATUS_REG              "REG"
#define STATUS_NOT_REG          "UNR"
#define STATUS_WRONG_PWD        "WRP"
#define STATUS_ERR              "ERR"
#define STATUS_NOK              "NOK"
#define STATUS_NOT_LOGGED_IN    "NLG"

#define MSG_WRONG_PWD           "Incorrect password"
#define MSG_UNREGISTERED_USER   "User not registered"
#define MSG_USER_NOT_LOGGED_IN  "User not logged in"
#define MSG_INVALID_REQUEST     "Invalid request"

#define MAX_MSG_LENGTH          256
#define STATUS_CODE_LENGTH      3       // Response status codes are <= 3 chars.

// versions()-specific constants (unspecified by the protocol).
#define MAX_TCP_REPLY_LENGTH    16384   // ~16 KB: large enough for >100 peer entries.
#define PUB_TIME_MAX_LEN        31      // Observed format as returned by the DS: YYYYMMDD-HHMMSS (e.g. 20261224-235959).
#define AVAILABILITY_AVL        "AVL"

// list()-specific constants (unspecified by the protocol).
#define MAX_LIST_REPLY_LENGTH   2048    // Large enough for replies with 50 filenames.

// where_peer()-specific constants.
#define PEER_IP_FIELD_LEN       16
#define PEER_PORT_FIELD_LEN     6


// Mapping logic: Status code vs corresponding message (that gets displayed to the user).
typedef struct { 
    const char *status;
    const char *message;
} StatusMsg;

static const StatusMsg login_replies[] = {
    {STATUS_OK,  "Successful login"},
    {STATUS_REG, "New user registered"},
    {STATUS_NOK, MSG_WRONG_PWD},
    {STATUS_ERR, MSG_INVALID_REQUEST},
};

static const StatusMsg logout_replies[] = {
    {STATUS_OK,  "Successful logout"},
    {STATUS_NOT_LOGGED_IN, MSG_USER_NOT_LOGGED_IN},
    {STATUS_NOT_REG, MSG_UNREGISTERED_USER},
    {STATUS_WRONG_PWD, MSG_WRONG_PWD},
    {STATUS_ERR, MSG_INVALID_REQUEST},
};

static const StatusMsg unregister_replies[] = {
    {STATUS_OK,  "Successful unregister"},
    {STATUS_NOK, MSG_USER_NOT_LOGGED_IN},
    {STATUS_NOT_REG, MSG_UNREGISTERED_USER},
    {STATUS_WRONG_PWD, MSG_WRONG_PWD},
    {STATUS_ERR, MSG_INVALID_REQUEST},
};

static const StatusMsg publish_replies[] = {
    {STATUS_OK,  "Successful publication"},
    {STATUS_NOT_LOGGED_IN, MSG_USER_NOT_LOGGED_IN},
    {STATUS_NOT_REG, MSG_UNREGISTERED_USER},
    {STATUS_WRONG_PWD, MSG_WRONG_PWD},
    {STATUS_NOK, "Unsuccessful publication"},
    {STATUS_ERR, MSG_INVALID_REQUEST}
};

static const StatusMsg remove_replies[] = {
    {STATUS_OK, "Successful removal"},
    {STATUS_NOT_LOGGED_IN, MSG_USER_NOT_LOGGED_IN},
    {STATUS_NOT_REG, MSG_UNREGISTERED_USER},
    {STATUS_WRONG_PWD, MSG_WRONG_PWD},
    {STATUS_NOK, "Resource not found"},
    {STATUS_ERR, MSG_INVALID_REQUEST}
};

static const StatusMsg list_replies[] = {
    {STATUS_NOK, "No resources are currently known"},
    {STATUS_ERR, MSG_INVALID_REQUEST},
};

static const StatusMsg versions_replies[] = {
    {STATUS_NOK, "No peers currently available for this resource"},
    {STATUS_ERR, MSG_INVALID_REQUEST},
};

static const char *lookup_message(const StatusMsg *table, int n, const char *status) {
    for (int i = 0; i < n; i++)
        if (strcmp(table[i].status, status) == 0)
            return table[i].message;
    return "Unrecognized reply from DS";
}

#define LOOKUP(table, status) lookup_message(table, sizeof(table) / sizeof(table[0]), status)

/**
 * @brief Parses the reply header from the DS and extracts the reply code, status, and header length. Checking malformed & unexpected replies
 * @param reply The reply string received from the DS.
 * @param reply_code Buffer to store the extracted reply code
 * @param status Buffer to store the extracted status
 * @param header_len Pointer to an integer to store the length of the header
 * @return 0 if the header was successfully parsed, 1 if the reply is malformed or unexpected
 */
static int parseReplyHeader(const char *reply, char *reply_code, char* status, int *header_len){
    if (sscanf(reply, "%3s %3s%n", reply_code, status, header_len) != 2 ||
        strlen(reply_code) != 3 || isspace((unsigned char)reply[0]) || 
        reply[3] != ' ' || isspace((unsigned char)reply[4]) || 
        (reply[*header_len] != '\n' && reply[*header_len] != ' ')) {
        return 1;
    }
    return 0;
}

// Checks the reply's structure is consistent with the specified protocol: fields 
// must be separated by exactly one space, no control characters can exist (e.g., 
// '\t', '\r', '\0'), there must be exactly one '\n' (as the last byte), and the 
// number of spaces within the reply must match the expected number of fields, to 
// ensure they are all spaced from each other (i.e., to prevent sscanf from reading 
// malformed replies with non-spaced fields into consecutive variables).
// NOTE: Cannot be used within RGT, since its data may contain any byte.
static int checkReplyStructure(const char *reply, ssize_t n, int fields_per_entry) {
    int spaces = 0;

    if (n < 2 || reply[n - 1] != '\n')
        return 0;
    for (ssize_t i = 0; i < n - 1; i++) {
        unsigned char c = (unsigned char) reply[i];
        if (c == ' ') {
            // Checks for a leading or a double space (or a space before the final '\n').
            if (i == 0 || reply[i - 1] == ' ' || i == n - 2)
                return 0;
            spaces++;
        } else if (c < 0x20 || c == 0x7F) { // Control chars (including an early '\n' or '\0').
            return 0;
        }
    }

    // Exactly one space must separate the code, status and reply fields.
    int fields = spaces - 1;
    return fields >= 0 && fields % fields_per_entry == 0;
}


void login(CommandParser *parser) {
    char request[MAX_MSG_LENGTH + 1];
    char reply[MAX_MSG_LENGTH + 1];
    char reply_code[STATUS_CODE_LENGTH + 1];
    char status[STATUS_CODE_LENGTH + 1];

    if (parser->state->user.loggedIn) {
        printf("Already logged in. Logout first\n");
        return;
    }

    snprintf(request, sizeof(request), "LIN %s %s %d\n", parser->args[1], parser->args[2], parser->state->peer_tcp_port);
    ssize_t n = send_and_recv(parser->state->udp_fd, parser->state->ds_addr, request, reply, sizeof(reply));
    if (n == -1)
        return;


    int header_len = 0; 
    if(parseReplyHeader(reply, reply_code, status, &header_len) || 
        reply[header_len] != '\n' || reply[header_len + 1] != '\0' || n != header_len + 1 ){ //looks for unexpected extra fields 
        printf("Unexpected reply from DS after login attempt\n");
        return;
    }

    
    
    if (strcmp(reply_code, LOGIN_EXPECTED_REPLY_CODE) != 0) {
        printf("Unexpected reply code obtained from DS after login attempt: %s\n", reply_code);
        return;
    }

    printf("%s\n", LOOKUP(login_replies, status));

    if (strcmp(status, STATUS_OK) == 0 || strcmp(status, STATUS_REG) == 0) {
        parser->state->user.loggedIn = 1;
        strncpy(parser->state->user.UID, parser->args[1], UID_LEN + 1);
        strncpy(parser->state->user.password, parser->args[2], PWD_LEN + 1);
    }
}

void logout(CommandParser *parser) {
    char request[MAX_MSG_LENGTH + 1];
    char reply[MAX_MSG_LENGTH + 1];
    char reply_code[STATUS_CODE_LENGTH + 1];
    char status[STATUS_CODE_LENGTH + 1];

    if (!parser->state->user.loggedIn) {
        printf("No user is currently logged in\n");
        return;
    }

    snprintf(request, sizeof(request), "LOU %s %s\n", parser->state->user.UID, parser->state->user.password);
    ssize_t n = send_and_recv(parser->state->udp_fd, parser->state->ds_addr, request, reply, sizeof(reply)); 
    if (n == -1)
        return;

    int header_len = 0; 
    if(parseReplyHeader(reply, reply_code, status, &header_len) || 
        reply[header_len] != '\n' || reply[header_len + 1] != '\0' || n != header_len + 1){ //looks for unexpected extra fields 
        printf("Unexpected reply from DS after logout attempt\n");
        return;
    }


    if (strcmp(reply_code, LOGOUT_EXPECTED_REPLY_CODE) != 0) {
        printf("Unexpected reply code obtained from DS after logout attempt: %s\n", reply_code);
        return;
    }

    printf("%s\n", LOOKUP(logout_replies, status));

    // If the DS holds no valid session for our user (NLG/UNR/WRP, i.e., if the 
    // same user somehow logged out, unregistered, or re-registered with another 
    // password elsewhere), ensure the local state also gets synchronized.
    if (strcmp(status, STATUS_OK) == 0 ||
        strcmp(status, STATUS_NOT_LOGGED_IN) == 0 ||
        strcmp(status, STATUS_NOT_REG) == 0 ||
        strcmp(status, STATUS_WRONG_PWD) == 0)
        parser->state->user.loggedIn = 0;
}

void unregister(CommandParser *parser) {
    char request[MAX_MSG_LENGTH + 1];
    char reply[MAX_MSG_LENGTH + 1];
    char reply_code[STATUS_CODE_LENGTH + 1];
    char status[STATUS_CODE_LENGTH + 1];

    if (!parser->state->user.loggedIn) {
        printf("No user is currently logged in\n");
        return;
    }

    snprintf(request, sizeof(request), "UNR %s %s\n", parser->state->user.UID, parser->state->user.password);
    ssize_t n = send_and_recv(parser->state->udp_fd, parser->state->ds_addr, request, reply, sizeof(reply)); 
    if (n == -1)
        return;


    int header_len = 0; 
    if(parseReplyHeader(reply, reply_code, status, &header_len) || 
        reply[header_len] != '\n' || reply[header_len + 1] != '\0' || n != header_len + 1){ //looks for unexpected extra fields 
        printf("Unexpected reply from DS after unregister attempt\n");
        return;
    }


    if (strcmp(reply_code, UNREGISTER_EXPECTED_REPLY_CODE) != 0) {
        printf("Unexpected reply code obtained from DS after unregister attempt: %s\n", reply_code);
        return;
    }

    printf("%s\n", LOOKUP(unregister_replies, status));

    // If the DS holds no valid session for our user (NOK/UNR/WRP, i.e., if the 
    // same user somehow logged out, unregistered, or re-registered with another 
    // password elsewhere), ensure the local state also gets synchronized.
    if (strcmp(status, STATUS_OK) == 0 ||       // The DS logs the user out before unregistering it.
        strcmp(status, STATUS_NOK) == 0 ||
        strcmp(status, STATUS_NOT_REG) == 0 ||
        strcmp(status, STATUS_WRONG_PWD) == 0)
        parser->state->user.loggedIn = 0;
}

void publishFile(CommandParser *parser, long fileSize) {
    char request[MAX_MSG_LENGTH + 1];
    char reply[MAX_MSG_LENGTH + 1];
    char reply_code[STATUS_CODE_LENGTH + 1];
    char status[STATUS_CODE_LENGTH + 1];
    
    if(!parser->state->user.loggedIn){
        printf("No user is currently logged in\n");
        return;
    }

    snprintf(request, sizeof(request), "PUB %s %s %s %ld %s\n", 
    parser->state->user.UID, parser->state->user.password, parser->args[1], fileSize, parser->args[2]);
    ssize_t n = send_and_recv(parser->state->udp_fd, parser->state->ds_addr, request, reply, sizeof(reply)); 
    if(n == -1){
        return;
    }
    
    int header_len = 0; 
    if(parseReplyHeader(reply, reply_code, status, &header_len) || 
        reply[header_len] != '\n' || reply[header_len + 1] != '\0' || n != header_len + 1){ //looks for unexpected extra fields 
        printf("Unexpected reply from DS after publish attempt\n");
        return;
    }


    if (strcmp(reply_code, PUBLISH_EXPECTED_REPLY_CODE) != 0) {
        printf("Unexpected reply code obtained from DS after publish attempt: %s\n", reply_code);
        return;
    }

    printf("%s\n", LOOKUP(publish_replies, status));

    // If the DS holds no valid session for our user (NLG/UNR/WRP, i.e., if the 
    // same user somehow logged out, unregistered, or re-registered with another 
    // password elsewhere), ensure the local state gets synchronized.
    if (strcmp(status, STATUS_NOT_LOGGED_IN) == 0 ||
        strcmp(status, STATUS_NOT_REG) == 0 ||
        strcmp(status, STATUS_WRONG_PWD) == 0)
        parser->state->user.loggedIn = 0;
}

void removeFile(CommandParser *parser){
    char request[MAX_MSG_LENGTH + 1];
    char reply[MAX_MSG_LENGTH + 1];
    char reply_code[STATUS_CODE_LENGTH + 1];
    char status[STATUS_CODE_LENGTH + 1]; 
    
    if(!parser->state->user.loggedIn){
        printf("No user is currently logged in\n");
        return;
    }

    snprintf(request, sizeof(request), "REM %s %s %s\n", parser->state->user.UID, parser->state->user.password, parser->args[1]);
    ssize_t n = send_and_recv(parser->state->udp_fd, parser->state->ds_addr, request, reply, sizeof(reply)); 
    if(n == -1){
        return;
    }

    int header_len = 0; 
    if(parseReplyHeader(reply, reply_code, status, &header_len) || 
        reply[header_len] != '\n' || reply[header_len + 1] != '\0' || n != header_len + 1){ //looks for unexpected extra fields 
        printf("Unexpected reply from DS after remove file attempt\n");
        return;
    }


    if (strcmp(reply_code, REMOVE_EXPECTED_REPLY_CODE) != 0) {
        printf("Unexpected reply code obtained from DS after remove attempt: %s\n", reply_code);
        return;
    }

    printf("%s\n", LOOKUP(remove_replies, status));

    // If the DS holds no valid session for our user (NLG/UNR/WRP, i.e., if the 
    // same user somehow logged out, unregistered, or re-registered with another 
    // password elsewhere), ensure the local state gets synchronized.
    if (strcmp(status, STATUS_NOT_LOGGED_IN) == 0 ||
        strcmp(status, STATUS_NOT_REG) == 0 ||
        strcmp(status, STATUS_WRONG_PWD) == 0)
        parser->state->user.loggedIn = 0;
    
}


void listFiles(CommandParser *parser) {
    // No login required - as detailed by the protocol spec.
    
    char request[MAX_MSG_LENGTH + 1];
    char reply[MAX_LIST_REPLY_LENGTH + 1];
    char reply_code[STATUS_CODE_LENGTH + 1];
    char status[STATUS_CODE_LENGTH + 1];
    int header_len = 0;
 
    snprintf(request, sizeof(request), "LST\n");

    ssize_t n = send_and_recv(parser->state->udp_fd, parser->state->ds_addr, request, reply, sizeof(reply));
    if (n == -1)
        return;
 
    if(!checkReplyStructure(reply, n, RLS_FIELDS_PER_ENTRY) || parseReplyHeader(reply, reply_code, status, &header_len)){
        printf("Unexpected reply from DS after list attempt\n");
        return;
    }

    if (strcmp(reply_code, LIST_EXPECTED_REPLY_CODE) != 0) {
        printf("Unexpected reply code obtained from DS after list attempt: %s\n", reply_code);
        return;
    }

    if (strcmp(status, STATUS_OK) != 0) {
        printf("%s\n", LOOKUP(list_replies, status));
        return;
    }
 
    // Parse any existing consecutive filenames, one by one.
    int pos = header_len;
    int len = (int) strlen(reply);
    int files_found = 0;

    while (pos < len) {
        char filename[FILENAME_MAX_LEN + 1];
        int consumed = 0;
 
        // NOTE: Hardcoded field width.
        int matched = sscanf(reply + pos, "%24s%n", filename, &consumed);
        
        if (matched != 1) {
            // Normal end of the list
            break;
        }

        if(!checkFilename(filename) || 
            (reply[pos + consumed] != ' ' && reply[pos + consumed] != '\n')){ //verifies if filename is delimited by space or \n
            printf("Unexpected filenames obtained from DS after list attempt: %s\n", filename);
            return;
        }

        // Break the loop if more than 50 files are received (which breaks the protocol).
        if (files_found == MAX_LIST_ENTRIES) {
            printf("Unexpected reply from DS: more than %d filenames, only the first %d were listed\n", MAX_LIST_ENTRIES, MAX_LIST_ENTRIES);
            break;
        }
 
        printf("%s\n", filename);
        files_found++;
        pos += consumed;
    }
 
    if (!files_found)
        printf("Unexpected reply from DS: status OK but no filenames found\n");
}

void versionsFile(CommandParser *parser, const char *filename) {
    // No login required (as with list) - the spec does not ask for it.

    char request[MAX_MSG_LENGTH + 1];
    char reply[MAX_TCP_REPLY_LENGTH + 1];
    char reply_code[STATUS_CODE_LENGTH + 1];
    char status[STATUS_CODE_LENGTH + 1];
    int header_len = 0;
    PeerList *list = &parser->state->peer_list;

    snprintf(request, sizeof(request), "VRS %s\n", filename);

    // Reset the list each time the command gets run.
    list->count = 0;
    list->filename[0] = '\0';

    ssize_t n = tcp_exchange(parser->state->ds_tcp_addr, request, reply, sizeof(reply));
    if (n == -1)
        return;
    
    if(!checkReplyStructure(reply, n, RVR_FIELDS_PER_ENTRY) || parseReplyHeader(reply, reply_code, status, &header_len)){
        printf("Unexpected reply from DS after versions attempt\n");
        return;
    }

    if (strcmp(reply_code, VERSIONS_EXPECTED_REPLY_CODE) != 0) {
        printf("Unexpected reply code obtained from DS after versions attempt: %s\n", reply_code);
        return;
    }

    if (strcmp(status, STATUS_OK) != 0) {
        printf("%s\n", LOOKUP(versions_replies, status));
        return;
    }

    // Parse any consecutive "UID Fsize label publication_time availability" 
    // groups, one by one.
    int pos = header_len;
    int len = (int) strlen(reply);
    int peers_found = 0;

    while (pos < len) {
        char uid[UID_LEN + 1];
        char label[LABEL_MAX_LEN + 1];
        char pub_time[PUB_TIME_MAX_LEN + 1];
        char availability[AVAILABILITY_LEN + 1];
        long fsize;
        int consumed = 0;
        int fsize_start = 0, fsize_end = 0;

        int matched = sscanf(reply + pos, "%6s %n%ld%n %20s %31s %3s%n",
                             uid, &fsize_start, &fsize, &fsize_end, label, pub_time, availability, 
                             &consumed);
        if (matched == EOF)
            break;      // Normal end (only the trailing '\n' was left)
        if (matched != 5 || !checkUID(uid) || !checkFileSize(fsize) || !checkLabel(label) ||
            (strcmp(availability, "AVL") != 0 && strcmp(availability, "NAV") != 0) ||
            !isdigit((unsigned char) reply[pos + fsize_start]) || fsize_end - fsize_start > FSIZE_MAX_DIGITS) {
            printf("Unexpected reply from DS: a malformed peer entry was found\n");
            list->count = 0;    // Ensure there is no way to use a candidate from a bad reply.
            break;
        }

        int available = strcmp(availability, AVAILABILITY_AVL) == 0;

        printf("%s | %ld bytes | %s | %s | %s\n", uid, fsize, label, pub_time,
               available ? "Available" : "Not available");

        if (list->count < MAX_PEER_CANDIDATES) {
            PeerCandidate *p = &list->peers[list->count++];
            snprintf(p->uid, sizeof(p->uid), "%s", uid);
            p->available = available;
        }

        peers_found++;
        pos += consumed;
    }

    if (list->count > 0)
        snprintf(list->filename, sizeof(list->filename), "%s", filename);

    if (!peers_found)
        printf("Unexpected reply from DS: status OK but no peer entries found\n");
}

static int confirmOverwrite(const char *filename) {
    char answer[8]; 

    printf("%s already exists, overwrite? [y/N] ", filename);
    fflush(stdout);
    if (fgets(answer, sizeof(answer), stdin) == NULL)
        return 0;

    // In case of malformed input, ensure nothing gets left in stdin.
    if (strchr(answer, '\n') == NULL) {
        int c;
        while ((c = getchar()) != '\n' && c != EOF);
    }
    
    return answer[0] == 'y' || answer[0] == 'Y';
}

// Returns a candidate with a specific UID from the list of candidates retrieved 
// the last time the versions command was run (or NULL, if not found).
static const PeerCandidate *findCandidate(const PeerList *list, const char *uid) {
    for (int i = 0; i < list->count; i++)
        if (strcmp(list->peers[i].uid, uid) == 0)
            return &list->peers[i];
    return NULL;
}

void getFile(CommandParser *parser, const char *filename, const char *targetUID) {
    AppState *state = parser->state;
    PeerList *list = &state->peer_list;
    int tried = 0;

    // Check if the versions command has already been run for this file.
    if (list->count == 0 || strcmp(list->filename, filename) != 0) {
        printf("Run versions %s first\n", filename);
        return;
    }

    // With a target UID, check it before asking to overwrite anything.
    if (targetUID != NULL) {
        const PeerCandidate *target = findCandidate(list, targetUID);

        if (state->user.loggedIn && strcmp(targetUID, state->user.UID) == 0) {  //get command extension
            printf("Cannot download from yourself\n");
            return;
        }
        if (target == NULL) {
            printf("Peer %s is not among the peers returned by versions\n", targetUID);
            return;
        }
        if (!target->available) {
            printf("Peer %s is not available\n", targetUID);
            return;
        }
    }

    if (access(filename, F_OK) == 0 && !confirmOverwrite(filename))
        return;

    for (int i = 0; i < list->count; i++) {
        const PeerCandidate *p = &list->peers[i];
        char ip[INET_ADDRSTRLEN];
        int port;
        long size;

        // With a target UID, only that peer is tried.
        if (targetUID != NULL && strcmp(p->uid, targetUID) != 0)    //get command extension
            continue;
        if (!p->available)
            continue;
        // Skip ourselves: our peer server runs in this same loop, so a GET to 
        // our own address would block until the timeout.
        if (state->user.loggedIn && strcmp(p->uid, state->user.UID) == 0)
            continue;

        tried++;

        // Re-check the peer's availability before connecting, in case it has logged 
        // out since versions got executed.
        int where = where_peer(state->udp_fd, state->ds_addr, filename, p->uid,
                               ip, sizeof(ip), &port);
                               
        if (stop_req)
            return;     // Ctrl+C: stop without further messages.
        if (where == WHERE_NOT_FOUND) {
            printf("Peer %s is no longer available\n", p->uid);
            continue;
        }
        if (where == WHERE_ERROR) {
            printf("Could not locate peer %s (unexpected or no reply from DS)\n", p->uid);
            continue;
        }

        printf("Trying peer %s (%s:%d)\n", p->uid, ip, port);
        
        int result = peer_download(ip, port, filename, &size);
        if (result == PEER_DL_OK) {
            printf("Downloaded %s (%ld bytes) to ./%s\n", filename, size, filename);
            return;
        }
        if (stop_req)
            return;     // Ctrl+C during the download.
        if (result == PEER_DL_REFUSED)
            printf("Peer %s does not have the file\n", p->uid);
        else
            printf("Download from peer %s failed\n", p->uid);
    }

    if (tried == 0)
        printf("No available peers for this resource\n");
    else if (targetUID == NULL)     // A target's failure was already reported above.
        printf("Could not download %s from any peer\n", filename);
}

void whereFile(CommandParser *parser) {
    const char* filename = parser->args[1];
    const char* uid = parser->args[2];
    char peer_ip[INET_ADDRSTRLEN];
    int peer_port;

    int result = where_peer(parser->state->udp_fd, parser->state->ds_addr, 
                            filename, uid, peer_ip, sizeof(peer_ip), &peer_port);
    
    if (result == WHERE_NOT_FOUND) {
        printf("Peer %s is not publishing %s (or is not available)\n", uid, filename);
        return;
    }
    if (result == WHERE_ERROR) {
        printf("Unexpected reply from DS after where attempt\n");
        return;
    }

    printf("Peer %s address: %s:%d (currently sharing '%s')\n", uid, peer_ip, peer_port, filename);
}

int where_peer(int fd, struct addrinfo *res, const char *filename, const char *uid,
               char *ip_out, size_t ip_len, int *port_out) {
    char request[MAX_MSG_LENGTH + 1];
    char reply[MAX_MSG_LENGTH + 1];
    char reply_code[STATUS_CODE_LENGTH + 1];
    char status[STATUS_CODE_LENGTH + 1];
    char ip[PEER_IP_FIELD_LEN + 1];
    char port_str[PEER_PORT_FIELD_LEN + 1];
    struct in_addr addr;
    int header_len = 0;
    int consumed = 0;
    int port;

    snprintf(request, sizeof(request), "WHR %s %s\n", filename, uid);

    ssize_t n = send_and_recv(fd, res, request, reply, sizeof(reply));
    if (n == -1)
        return WHERE_ERROR;

    if(!checkReplyStructure(reply, n, RWH_FIELDS_PER_ENTRY) || parseReplyHeader(reply, reply_code, status, &header_len))
        return WHERE_ERROR;

    if (strcmp(reply_code, WHERE_EXPECTED_REPLY_CODE) != 0)
        return WHERE_ERROR;

    // NOK - ensure nothing follows it.
    if (strcmp(status, STATUS_NOK) == 0)
        return (reply[header_len] == '\n' 
            && n == header_len + 1) ? WHERE_NOT_FOUND : WHERE_ERROR;

    if (strcmp(status, STATUS_OK) != 0)
        return WHERE_ERROR;

    // OK - must conform to the " <IP> <port>\n" format.
    if (reply[header_len] != ' ' ||
        sscanf(reply + header_len, "%16s %6s%n", ip, port_str, &consumed) != 2 ||
        reply[header_len + consumed] != '\n' || n != header_len + consumed + 1)
        return WHERE_ERROR;

    // Check if the IPv4 is valid.
    if (inet_pton(AF_INET, ip, &addr) != 1)
        return WHERE_ERROR;

    if (!checkPortStr(port_str, &port))
        return WHERE_ERROR;

    if (ip_out != NULL)
        snprintf(ip_out, ip_len, "%s", ip);
    if (port_out != NULL)
        *port_out = port;

    return WHERE_FOUND;
}