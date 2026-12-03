NetBoX - User Application
Redes de Computadores 2026/2027 - Phase III
Instituto Superior Técnico
Lisbon, December 3rd, 2026

Group: 78
Members: Luís Almeida (52370), Gonçalo Rafael (113528)


1. BUILD AND RUN
----------------

  make            Builds the 'user' executable in the current directory.
  make clean      Removes the executable and object files.

  ./user -m peerport [-n DSIP] [-p DSport]

    -m peerport   TCP port where this application accepts file requests
                  from other users (mandatory, 1-65535).
    -n DSIP       IP address (or hostname) of the Directory Server.
                  Default: 193.136.138.142
    -p DSport     Port of the Directory Server. Default: 59000
                  The same port number is used for both UDP and TCP.


2. COMMANDS
-----------

  login UID password        Log in, or register on the first login.
  logout                    End the current session.
  unregister                Unregister the logged-in user (also logs out).
  publish filename label    Advertise a local file to other users.
  remove filename           Stop advertising a published file.
  list                      List the files known to the DS (max. 50).
  versions filename         List the users publishing a file, with size,
                            label, publication time and availability.
  get filename [UID]        Download a file from a peer (see 3.2).
  where filename UID        Show the address (IP and TCP port) of a user
                            currently publishing a file (see 3.8).
  exit                      Exit (only allowed when logged out).

  End of input (Ctrl+D on an empty line) and Ctrl+C also terminate the
  application.

  list and where do not require a login, as stated in the specification
  (LST and WHR). The statement says nothing about login for versions or
  get; we chose not to require it either, consistently with list and where
  (get itself relies on WHR requests).


3. DESIGN CHOICES AND ASSUMPTIONS
---------------------------------

3.1 Event loop
  The application multiplexes the keyboard and the peer listening socket
  with select() (with a 5 s timeout). Standard input is unbuffered, so that
  select() sees every pending line, including several pasted at once.
  Lines longer than 255 characters are rejected as a whole.

3.2 Downloads (get)
  - 'get filename' requires a previous 'versions filename', as the file is
    downloaded from "one of the peers previously returned by the DS".
  - Available candidates are tried in order, skipping our own UID. Each one
    is re-checked with WHR right before connecting, as its availability may
    have changed since 'versions'; then the file is requested with GET.
  - Extension: 'get filename UID' downloads from that specific peer only.
    This follows section 8 of the statement (Open Issues), which encourages
    extending the protocol. It changes the user interface only: the messages
    exchanged (WHR, GET) are exactly those of the specification. The UID
    must appear in the last 'versions' result; downloading from our own
    UID, or from a peer reported as unavailable, is refused with a message.
  - The file is received into "<filename>.part" and renamed to <filename>
    only when complete. On any failure the partial file is deleted and an
    existing <filename> is left untouched. If <filename> already exists, the
    user is asked to confirm before it is overwritten.
  - Ctrl+C during a download cancels it and exits the application.

3.3 Serving files to peers
  A GET request is only served if it is well formed, the user is logged
  in, the file is a regular file in the current directory within the 10 MB
  limit, and the DS confirms (via WHR) that this user currently publishes
  it. Otherwise the reply is RGT NOK. A malformed GET (bad framing or an
  invalid filename) gets RGT ERR, and a message that isn't a GET at all
  gets a bare ERR, as the statement specifies for unexpected protocol
  messages (section 4.3).
  The file's type and size are checked on the opened file, so the size
  announced always matches the bytes sent.

3.4 RGT message layout
  The statement does not fully specify the layout of RGT OK. We send:
    RGT OK <Fsize> <Fdata>\n
  i.e. a single space after the size, exactly Fsize bytes of data, and a
  final '\n'. The receiving side checks the header, reads exactly Fsize
  bytes and verifies the final '\n'.
  The space before the data is required even for an empty file, so an
  empty file is sent as "RGT OK 0 \n"; a reply of "RGT OK 0\n" (without
  that space) is treated as malformed.
  A reply carries exactly one Fsize/Fdata pair: the '*' in the statement's
  format (RGT status [Fsize Fdata]*) is an error, as confirmed by the
  professor.

3.5 Validation
  - User input is validated as in section 4.4 of the statement before any
    request is sent (UID, password, filename, label, ports). For publish,
    the file must exist, be a regular file and be at most 10 MB.
  - Replies from the DS are validated strictly: the expected three-letter
    reply code and a known status, fields separated by exactly one space,
    no control characters, exactly one '\n' as the last byte, and the
    expected number of fields (5 per RVR entry, 2 in RWH OK).
  - Each filename in RLS, and every field of each RVR entry (UID, Fsize
    with at most 8 digits and within 10 MB, label, availability AVL/NAV),
    is validated as in section 4.4. If any RVR entry is malformed, none of
    the reply's peers can be used by get.
  - As required by section 5.3, a malformed reply ends the interaction and
    the user is informed. For list, the names before an invalid one may
    already have been shown when the error is reported.
  - publication_time is displayed as received (format observed from the
    DS: YYYYMMDD-HHMMSS).

3.6 Session state
  The DS keeps one session per UID, shared by every application logged in
  with it (observed on the real DS): if the same UID logs out, unregisters
  or re-registers with another password elsewhere, our next request is
  answered with NLG, UNR or WRP (NOK, UNR or WRP for unregister). In those
  cases the local login state is cleared as well, so that the user can log
  in again or exit. A timeout never clears it.

3.7 Timeouts
  Requests to the DS (UDP and TCP) and peer transfers time out after 5 s
  without progress, so the application never blocks indefinitely on the
  network.

3.8 The where command
  Section 2 of the statement lists "Search for a resource (where)" among
  the platform's features, but section 3.1 does not define it as a
  command. We implemented 'where filename UID', which sends a WHR request
  (section 4.1) and shows the IP address and TCP port of that user, if it
  currently publishes the file and has an active session. The same request
  is used internally by get to locate each peer (see 3.2).


4. KNOWN LIMITATIONS
--------------------

  - UDP requests are not retransmitted: a lost request or reply results in
    a timeout message. The sender of UDP replies is not verified, and a
    reply arriving after its timeout may be read as the reply to the next
    request of the same type.
  - Peer requests are served one at a time, inside the main loop. While a
    file is being served (or downloaded), keyboard input and other peers
    wait. The 5 s timeout applies to each send/receive, not to a whole
    transfer, so a very slow peer can delay the application further.
  - Exiting with Ctrl+C or Ctrl+D does not log the user out of the DS.
    Ctrl+C while a file is being served to a peer that stopped reading
    takes effect only when that transfer times out.
  - Only the first 32 peers returned by 'versions' are kept as candidates
    for 'get'. Peers reported as unavailable are not re-checked.
  - The connect() timeout relies on SO_SNDTIMEO, which Linux applies to
    connect(); on other systems (e.g. macOS) connecting may take longer.
  - Ports are accepted in the range 1-65535, as the statement specifies;
    the app doesn't check privileges. Binding to a port below 1024
    requires them on Linux, so as a normal user it fails and the app
    reports the error and exits.


5. FILES
--------

  main.c                     Entry point: arguments, setup, select() loop.
  inputHandlers.c/.h         Command table, argument checks and dispatch.
  inputValidation.c/.h       Validation of fields and local files.
  commands.c/.h              DS protocol logic for each command, and the
                             get command's peer selection.
  udp.c/.h                   UDP socket setup and exchanges with the DS.
  tcp.c/.h                   TCP exchanges with the DS; write_all helper.
  peer_server.c/.h           Listening socket and serving of GET requests.
  peer_client.c/.h           Downloading files from other peers.
  protocol.h                 Limits defined by the protocol specification.
  app_state.h                Shared application state.
  user.h                     Logged-in user session.
  Makefile                   Build rules.