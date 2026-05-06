#ifndef __EOSBUILDER_MUON__
#define __EOSBUILDER_MUON__

/**
 * Muon detector tools
 *
 * Interfacing for muon detector readout clients.
 */

#include <stdint.h>

// Muon detector data structures based on muon_readout.cc format

/**
 * @struct MuonEvent
 * Single muon detector event (matches muon_t in readout).
 */

typedef struct {
    uint64_t timestamp;  //!< Timestamp in nanoseconds
    uint64_t data[3];    //!< 192 bits of detector data (136 bits used)
} MuonEvent;


typedef struct {
//    uint64_t timestamp;  //!< Timestamp in nanoseconds
    uint64_t data[3];    //!< 192 bits of detector data, (136 bits used)
} MuonDataEvent;
/**
 * @struct MuonData
 * Batch of muon events sent from production readout.
 */
typedef struct {
    uint64_t n_events;
    MuonDataEvent events[20];
} MuonData;

/**
 * Convert a muon timestamp to a hash table key.
 *
 * @param timestamp The muon timestamp
 * @param ts If non-null, returns normalized high-precision timestamp
 * @return The normalized key
 */
uint64_t muon_key(uint64_t timestamp, uint64_t* ts);

/**
 * Parse a muon packet.
 * 
 * Fills muon data into the event hash table.
 *
 * @param data The data buffer
 */
void accept_muon(char* data);

#endif
