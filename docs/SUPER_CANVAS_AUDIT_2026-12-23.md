# Joining Nodus instances into one super-canvas: what exists, what is missing (audit, 2026-12-23)

Owner: every connected instance shown as its own sphere slice with its edges; where an edge crosses to a remote canvas,
either funnel it through the official connection or negotiate end-to-end network nodes on either side.

**Decided by the owner, 2026-12-23:** build A, until it is time to try B. Linking is strictly clean, base-level Nodus:
nothing in it is made for a game, the house or Meowdoku, which are only canvases that may use it. Oracle has no GPU:
never plan, offer or place GPU work there.

## What exists, and how far it was proven

| Piece | What it does | Proven |
|---|---|---|
| Nodus link (`nodus_link.h`, `nodus.link` rows) | One authenticated connection, a control and a bulk FIFO each way; dialled out over `wss` through Apache; `LINK_HOST` / `LINK_DIAL` records in the canvas file | Windows <-> Oracle, 2026-11-23: 311/311, 926/926 after a 25 s outage, 323/323 after key rotation (`f0eaac4`) |
| Mesh rows (`mesh_seal/sign/verify/open`, canvas row) | One writer per canvas, encrypted read copies of it on other nodes | The same Windows <-> Oracle runs |
| UDP link (`nodus_link_udp.h`, `link_broker.py`) | A broker introduces two instances, which then talk directly, AES-256-GCM; the broker carries no link data | Code and broker exist (the broker is running); no two-network run found in this repo's record |
| Work sharing (`nodus_link_contracts.h`, `nodus_link_jobs.h`, `link_volunteer`, `LibraryVolunteerLane`) | Offers, leases, inputs and results of jobs over a link (GPU ones only to peers that have a GPU) | Between processes on this machine; no run on a second machine found |
| Contract ports | Work offers on 127.0.0.1 | Local by design |
| `udp_router`, `tcp_byte_stream`, REST rows | Service datagrams, raw byte streams, HTTP | In use, but they carry bytes: no instance identity, no edges |
| Graph report, edge meter, policy port | Everything the sphere draws and edits | Live on the house, and on a small second graph |

So canvas state shared with Oracle was verified. Oracle has no GPU, so any work shared with it is CPU work; no record of
such a job run there was found.

Running now: the house (no link records), `nodus-messenger` (Meowdoku's Nodus; an older host without the graph report or
policy port), the broker and two UDP routers. Oracle was not contacted for this audit.

## What is missing

1. **An instance's name in the numbering.** Canvases, tables and paths are numbered per host. A joined view needs
   (instance, canvas, table). Each instance keeps its own `topology` fingerprint; a change is still sent to one instance.
2. **The report over a link.** It is a page file plus loopback ports. It has to become packets on the link's control/bulk
   FIFOs: the structure when it changes, the readings at the viewer's chosen period.
3. **Pairing the two ends of a crossing edge.** Each host sees only its own send or receive row. Both ends know the link
   id, so (link id, stream) pairs them; the report does not carry it yet.
4. **Several roots in the page and the head.** Both draw the tree under canvas 0 only. An invisible parent whose children
   are the instances gives each its slice without changing the layout code.
5. **Consent.** Hosts refuse outside joins by default (`EXISTING_HOST_JOIN_AND_ROPE_FLOW_2026-11-14.md`). A graph's names
   and traffic are private data: showing them and editing them must be two separate grants, off by default.
6. **Clocks.** Rates must be per second of each instance's own run; game ticks of two hosts are not comparable.

## Crossing edges: the two routes

| | Funnel through the official connection | Direct end-to-end nodes |
|---|---|---|
| Built on | the wss link, with `BulkMux` typed streams | the UDP link and its broker |
| Works behind NAT | yes, one side dials out | usually, by hole punching; needs the funnel as fallback |
| Cost | every edge shares one socket pair, so a large stream delays the others; two hops for A -> hub -> B | one hop, own window per pair; more sockets and keys |
| Proven across machines | yes | not found |

## Options

- **A. Look first.** Instances that grant it send their report over the link; the page and head draw one slice each, with
  crossing edges paired. Editing stays with each instance. Smallest, and it measures what the next step should fix.
- **B. A, then the crossing edges as real cables.** A cable between two instances becomes a declared path with a `route`
  setting: funnel (default) or direct, switchable live like the other path settings.
- **C. The mesh as an upper layer of every canvas** (`MESH_CANVAS_UP_PORTS_2026-11-21.md`): each instance holds a table
  per node with that node's canvas in it. The fullest form of "implicit"; the most work, and every node carries it.

Recommended: A, with the funnel. Then B for the paths whose measurements ask for a direct route. A does not block C.

A is built from core pieces only: the canvas hook's `TimingSnapshot` answer (the whole graph and its readings in one U8
tensor, `canvas_timing_snapshot.h`) carried by the link's bulk rows, behind a gate that lets a peer read and never change.
It is proven first between two plain Nodus graphs. The house and Meowdoku's Nodus then join as ordinary instances.
