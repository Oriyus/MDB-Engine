/* Force-included into Lua's sources (Engine/CMakeLists.txt): a fixed seed for string hashes instead of one made from
   the time and addresses, so a table's pairs() order is the same every run (replays play scripts the same way). */
#define luai_makeseed(L) (0x5eedu + 0u * (unsigned)(sizeof(L)))
