# Remote house decisions

The remote decision canvas owns a request from arrival through recording
completion. A request selects one portal from the player's observed room.
PATHER solves from the player's feet against the authored room supports
and colliders. Walk / Collide follows the resulting conservative waypoints
on its own turns. The VCR DVI tap copies the player's rendered frames to
the recorder before forwarding the original to the video matrix. While a
decision is active, a successful frame receipt permits the next walk
clock offer. The recorder encodes the ordered RGBA stream as lossless FFV1
in Matroska. Existing raw RGBA recordings remain readable.

The HTTP host starts the native graph clock once, relays the canvas
ports and presents the delivered recording. Navigation, frame custody
and decision completion remain on the map canvases.

## Launch

For the separately laid remote house on Windows, use the installation's
runtime and the launcher.

```powershell
& .\nodus\tools\Start-HouseRemote.ps1
```

Open `http://127.0.0.1:8765/`. A different laid canvas can be supplied
with `-Canvas`. For a network listener, supply `-Bind` and, if needed,
`-Port`. Set `NODUS_REMOTE_TOKEN` in the launching environment before
binding a non-loopback address. The browser prompts for the token.

### Meowdoku Apache landing

The public route is `https://stichka.duckdns.org/marble-studio/`. The
Apache HTTPS vhost forwards that prefix to the game's HTTP listener on
`127.0.0.1:8767`. The game's existing access-token gate protects its REST
resources, including decision requests. The public landing page prompts
for the token. The token is retained in the local installation's
`studio-game/ordered-house/remote-access-token.txt`.

Launch the public backend from the workspace with the installed canvas:

```powershell
& .\nodus\tools\Start-HouseRemote.ps1 -Port 8767 -TransientContractPorts `
    -AccessTokenFile .\studio-game\ordered-house\remote-access-token.txt
```

Apache's deployed Meowdoku vhost maps `/marble-studio/` before its general
application routes. No direct external listener on port 8767 is needed.

## REST resources

| Method and resource | Response |
| --- | --- |
| `GET /api/decisions` | The observed room ordinal, name and adjacent portals supplied by PATHER. 202 while the room is initializing. |
| `POST /api/decisions` | JSON with a positive unique integer `ticket`, `room` and `portal`. 202 when accepted by the FIFO, 503 when full. Repeating the same ticket and decision is idempotent. |
| `GET /api/results/{ticket}` | 202 while walking or recording. 200 with the walk result, recording status, dimensions, frame count and video resource when finished. |
| `GET /api/video/{ticket}` | The finalized lossless FFV1 Matroska file, or raw RGBA bytes for a legacy recording. Explicit HTTP byte ranges are supported. |
| `GET /api/frames/{ticket}/{index}` | One zero-based RGBA frame decoded from the archive. HTTP gzip compression is available for transport, preserving the same pixels. |
| `GET /api/playback/{ticket}` | Prepared browser MP4 when available. It is a compressed presentation copy of the complete archive; the FFV1 original remains authoritative. |
| `GET /api/panorama/{ticket}` | A prepared equirectangular WebP or PNG when a take has a matching `panorama.json` receipt and image. |

The browser plays a prepared MP4 when available, otherwise the delivered
frames in order at 25 frames per second, the existing VCR's playback rate.
Playback does not advance the house. The existing archive can be packaged
without walking again using `python tools/bake_web_recordings.py <vcr>`. The
native compressed capture row also prepares the MP4 after finalizing FFV1.
The remote page takes portal labels from the installed map export using
the map's physical heading and local opening normals. Doors sharing a
bearing are numbered from left to right as seen from the source room.
The file is finalized only after the recording's finish order arrives.
The API returns completion from the graph's recorder receipt.

At present the native journey request is an adjacent-portal decision.
The returned journey action distinguishes a doorway approach from a
button approach. More elaborate actions and automatic continuation
through keyed lift stations require further graph integration. The
camera's view stream and frame order stream also need a shared revision
to certify a one-to-one correspondence between simulated states and
recorded frames.

The native still raster accepts a panoramic capture order with
`projection panorama`, a 2:1 `width` and `height`, and `eye x y z` in world
metres. It stitches six perspective images before applying the existing HDR
display law once. This primitive needs to be connected to the arrival
node's live scene and exposure schedule before the backbone can be baked.
The web viewer samples a completed surround texture through the original
Marble Studio projection families, including its nonrectilinear lenses.
Faceplate controls come from the authored `face_control` and machine-region
records; their physical bounds, hit testing and actuation remain graph work.
