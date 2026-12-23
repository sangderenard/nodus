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

## A, as built (2026-12-23)

Core Nodus only: nothing in it knows which product a graph belongs to.

- **Share** (`nodus_headless_share_graph`, host `--share-graph ID`, console `graph_share`): lets the peer of link ID look at
  this graph. Off until asked for; saved with the canvas. A peer can only ask for the graph and its readings: any other
  request it sends is ignored, and no setting can be changed through it.
- **View** (`nodus_headless_view_graph`, host `--view-graph ID:PERIOD_MS:NAME`, console `graph_view`): asks that peer on a
  period and keeps its last answer in this graph's report under NAME. Seeing and being seen are separate choices.
- **Open** (host `--open-link ID:PREFIX:PORT:KEYFILE`): a link declared in the canvas once it is loaded, unless it is there.
- **How:** three rows in the link's own tables (`nodus.graph.sort`, `.share`, `.view`), hook operation `PeerGraph`, one U8
  tensor per answer over the bulk rows. The funnel is therefore the official connection, never a second socket.
- **Drawn** as one sphere per instance, each on its own centre with space between; the link's two ends are paired into
  crossing paths. It is one sphere per Nodus instance, so two instances on one machine are two spheres.
- **Limits:** 32 peers; a peer silent for 30 s goes away. A dialer's tickets last at most 300 s, so after a dropped link it
  needs new ones (`link_renew`). A peer's settings cannot be edited from here.
- **Test:** `graph_peer_test` (two plain graphs over a real link).
- **Rejoining:** a dialled link's tables are saved with the canvas and keep every row and cable when the link is dialled
  again. A dialer that looks at its peer must ask to view again after a restart: the name is not restored by the dial.
- **End goal (owner, 2026-12-23):** the tensor library and workers on this PC, Oracle and Modal, joined like this, with steps
  of the rendering stack reproduced as CPU kernels so CPUs take work off the GPU. Modal gets GPU and CPU workers, Oracle CPU
  only (it has no GPU). Starting points: `src/kernels/kernel_cpu.cpp`, `module_library/source/tools/house/phong_raster.cpp`,
  and Turing's `examples/meowdoku/deploy/modal/subordinate_modal.py`. Nothing of this is built.

## B, as built (2026-12-23)

The owner asked for B: a FIFO from a canvas here to a canvas on another machine, over whichever network suits it, so
that work does not travel on the main link. Core Nodus only.

- **A crossing cable is a link of its own.** It has its own socket, windows and buffer, so it never waits for another
  cable's traffic. Console `cross_cable` joins it to a table on either side.
- **Buffer and pauses.** Each link has a large buffer. A side that is filling asks the other to pause before it is full
  and lets it go on when it has drained, so there is little back and forth. Sizes are not yet saved with the canvas.
- **The hub** (rows `nodus.link.hub` and `nodus.link.hub.sort`). Any link's control pair, top canvas to top canvas, also
  carries what the other cables between the same two instances need:
  - *Authentication.* The side that owns a cable offers it (`--hub-offer HUB:ID:TRANSPORT:HOST:PORT`, console
    `hub_offer`). The other side asks for it by name (`--hub-cable HUB:ID:OFFERED`, console `hub_cable`) and is sent where
    to dial and a credential for one connection that expires in 120 s. The cable's key never leaves its owner, and the
    asking side's saved canvas holds no key or address. A cable nobody offered is refused.
  - *Metadata.* Each side tells the other how its end of every cable stands (`nodus_headless_hub_peer`).
  Only the hub itself needs a key on both machines. Offers and cables are saved with the canvas (`LINK_OFFER`,
  `LINK_CABLE`) and open again after either side restarts.
- **Transports:** `ws`, `wss` and `udp`. UDP is Nodus's existing mechanism, unchanged: both sides greet the broker
  (`link_broker.py` behind `udp_router`), it tells each where the other is, they open a path to each other and then talk
  directly, encrypted. No link data passes through the broker.
- **Workers.** `--offer-worker ID:FILE.json` runs compiled laws for the peer of a link. The tensor state library can send
  a law order with its input tensors to such a worker, here or across a cable, put the outputs back into its own states,
  pass over a full worker and send unanswered work to another. The first law is the unshadowed light sum of the Phong
  shader (`turing/examples/nodus_laws/light_sum.py`), built for this PC and for Oracle's ARM processor.

| 256 points, 128 lamps, 36,004 bytes an order, this PC only | One at a time | 32 waiting at once |
|---|---|---|
| WebSocket on the loopback | 31.7 ms | 247 orders a second |
| UDP, met at the broker by the public name, cable offered over the hub | 46.5 ms | 251 orders a second |
| The law itself | 3.8 ms | 7.6 ms each |

**Not proven:** any of it between two machines or two networks. Hole punching through a real NAT is untested. The house's
own tensor library is not cabled to a worker.

**Limits:** an order in flight when a link drops is lost unless its sender sends it again (the library does). A cable laid
onto a table's Input row makes that row stop reading the host's own port; use a port of its own.

**Tests:** `link_hub_test` (add a broker's host, port and key file for the UDP case), `work_cable_test`,
`test_tensor_state_library_packets`. Timer: `nodus_work_time`, transport `hub-udp` for the last row.
