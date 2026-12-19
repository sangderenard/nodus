# House canvas ports the old shell served (2026-12-19)

The shell is now a system-access bridge only: it puts input, display info, the clock and the GPU on `shell.*` ports and
takes display frames and audio off them (`studio_shell.cpp`). The old shell code (kept for reference in
`turing/src/compiler/machine_desktop_runtime/house/`) also fed and read the house's canvas ports below from its own
simulation. Nothing serves them now. Every **fed** port needs a machine in the house that produces what the shell made;
a **read** port is either a machine's output for another machine (cable it) or was only for the shell's own GUI (it goes).

Found from the game's log: the Geometry Filter's visibility chip refuses every turn because the filter never receives
the Blueprint mesh (`rack_filter_mesh`): the shell reassembled the Blueprint's fiber packets (`blueprint_delivery`) into
the mesh and handed it on. No row in the house reassembles them now.

48 fed, 42 read.

| port | state | old shell site | builder site |
|---|---|---|---|
| `blueprint_delivery` | shell read it (now unread) | studio_blueprint_machine.cpp:621 | build_offices.cpp:429 |
| `blueprint_status` | shell read it (now unread) | studio_blueprint_machine.cpp:619 | build_offices.cpp:376 |
| `dt_status` | shell read it (now unread) | studio_map_machine.cpp:1912 | build_compute.cpp:1351 |
| `edit_answer` | shell read it (now unread) | studio_map_machine.cpp:4832 | build_objects.cpp:856 |
| `energy_state` | shell read it (now unread) | studio_map_machine.cpp:2403 | build_power.cpp:799, build_power.cpp:821 |
| `frame_out` | shell read it (now unread) | studio_blueprint_machine.cpp:789 | build_compute.cpp:938, build_offices.cpp:461 |
| `ground_state` | shell read it (now unread) | studio_map_machine.cpp:6691 | build_outdoors.cpp:542 |
| `hal_received` | shell read it (now unread) | studio_map_machine.cpp:7818 | build_offices.cpp:757 |
| `hal_status` | shell read it (now unread) | studio_map_machine.cpp:7808 | build_offices.cpp:756 |
| `hdr_result` | shell read it (now unread) | studio_map_machine.cpp:779 | build_compute.cpp:573 |
| `hdr_state` | shell read it (now unread) | studio_map_machine.cpp:781 | build_compute.cpp:574 |
| `hdr_still_events` | shell read it (now unread) | studio_map_machine.cpp:783 | build_compute.cpp:576 |
| `heavens_clouds` | shell read it (now unread) | studio_map_machine.cpp:6761 | build_outdoors.cpp:295 |
| `heavens_sky` | shell read it (now unread) | studio_map_machine.cpp:6775 | build_outdoors.cpp:269 |
| `heavens_state` | shell read it (now unread) | studio_map_machine.cpp:6789 | build_outdoors.cpp:303 |
| `house_clock_status` | shell read it (now unread) | studio_map_machine.cpp:2027 | — |
| `inventory_receipt` | shell read it (now unread) | studio_map_machine.cpp:4601 | build_objects.cpp:763 |
| `inventory_state` | shell read it (now unread) | studio_map_machine.cpp:4455 | build_objects.cpp:767 |
| `irrigation_state` | shell read it (now unread) | studio_map_machine.cpp:6736 | build_outdoors.cpp:372 |
| `light_mix` | shell read it (now unread) | studio_map_machine.cpp:687 | build_compute.cpp:662 |
| `light_panel_positions` | shell read it (now unread) | studio_map_machine.cpp:714 | build_compute.cpp:690 |
| `light_state` | shell read it (now unread) | studio_map_machine.cpp:681 | build_compute.cpp:661 |
| `local_receipt` | shell read it (now unread) | studio_map_machine.cpp:8152 | build_compute.cpp:1789 |
| `local_service_response` | shell read it (now unread) | studio_map_machine.cpp:8179 | build_compute.cpp:1819 |
| `map_state` | shell read it (now unread) | studio_map_machine.cpp:9421 | build_objects.cpp:229 |
| `phong_importance` | shell read it (now unread) | studio_map_machine.cpp:343 | build_compute.cpp:709 |
| `phong_panel` | shell read it (now unread) | studio_map_machine.cpp:341 | build_compute.cpp:708 |
| `phong_work_state` | shell read it (now unread) | studio_map_machine.cpp:338 | build_compute.cpp:705 |
| `pond_state` | shell read it (now unread) | studio_map_machine.cpp:6721 | build_outdoors.cpp:464 |
| `projector_picture` | shell read it (now unread) | studio_blueprint_machine.cpp:623 | build_offices.cpp:442 |
| `rack_pose_revision` | shell read it (now unread) | studio_view_rack.cpp:398 | build_compute.cpp:1515 |
| `room_gate_status` | shell read it (now unread) | studio_map_machine.cpp:2051 | build_timing.cpp:244 |
| `server_reports` | shell read it (now unread) | studio_map_machine.cpp:3810 | build_offices.cpp:517 |
| `slime_geometry` | shell read it (now unread) | studio_map_machine.cpp:1913 | build_compute.cpp:1298, build_compute.cpp:1349 |
| `slime_status` | shell read it (now unread) | studio_map_machine.cpp:1911 | build_compute.cpp:1350 |
| `target` | shell read it (now unread) | studio_map_machine.cpp:8709, studio_map_machine.cpp:8715 | build_offices.cpp:790 |
| `vcr_frame` | shell read it (now unread) | studio_blueprint_machine.cpp:466 | — |
| `video_status` | shell read it (now unread) | studio_blueprint_machine.cpp:476 | build_compute.cpp:976 |
| `walk_ai_receipt` | shell read it (now unread) | studio_map_machine.cpp:8156 | build_walk.cpp:398 |
| `walk_player` | shell read it (now unread) | studio_map_machine.cpp:8642 | build_walk.cpp:401 |
| `walk_receipt` | shell read it (now unread) | studio_map_machine.cpp:8773 | build_walk.cpp:397 |
| `walk_state` | shell read it (now unread) | studio_map_machine.cpp:8857 | build_walk.cpp:399 |
| `blueprint_press` | shell fed it (now nothing feeds it) | studio_blueprint_machine.cpp:816 | build_offices.cpp:375 |
| `blueprint_video` | shell fed it (now nothing feeds it) | studio_blueprint_machine.cpp:807 | build_offices.cpp:441 |
| `board_controls` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:4709 | build_compute.cpp:1702, build_objects.cpp:804 |
| `console_frame` | shell fed it (now nothing feeds it) | studio_blueprint_machine.cpp:314 | — |
| `curtain_seat` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:8374 | build_walk.cpp:403 |
| `dt_command` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:2568 | build_compute.cpp:1353 |
| `edit_ask` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:4822 | build_objects.cpp:855 |
| `frame_in` | shell fed it (now nothing feeds it) | studio_blueprint_machine.cpp:779 | build_compute.cpp:938, build_offices.cpp:460 |
| `ground_order` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:6683 | build_outdoors.cpp:541 |
| `hal_keys` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:5363 | build_offices.cpp:751 |
| `hal_led_pins` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:7906 | build_offices.cpp:750 |
| `hal_rx_supply` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:7800 | build_offices.cpp:755 |
| `hal_supply` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:7799 | build_offices.cpp:754 |
| `hdr_capture` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:818 | build_compute.cpp:577 |
| `hdr_controls` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:825 | build_compute.cpp:572 |
| `hdr_exposure` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:1603 | build_compute.cpp:571 |
| `hdr_linear` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:1608 | build_compute.cpp:570 |
| `hdr_still_preview` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:806 | build_compute.cpp:575 |
| `house_clock_order` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:2061 | — |
| `inventory_edit` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:4429 | build_objects.cpp:765 |
| `inventory_load` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:4446 | build_objects.cpp:766 |
| `inventory_order` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:4591 | build_objects.cpp:762 |
| `irrigation_order` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:6728 | build_outdoors.cpp:371 |
| `light_automation` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:1633, studio_map_machine.cpp:1642 | build_compute.cpp:683 |
| `light_hold` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:9233 | build_compute.cpp:657 |
| `light_limits` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:9225 | build_compute.cpp:660 |
| `light_link` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:9237 | build_compute.cpp:658 |
| `light_rate` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:9229 | build_compute.cpp:656 |
| `light_ray_in` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:1682 | build_compute.cpp:655 |
| `light_seed` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:9579 | build_compute.cpp:659 |
| `local_order` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:8143 | build_compute.cpp:1788 |
| `local_service_request` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:8169 | build_compute.cpp:1818 |
| `map_order` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:9413 | build_objects.cpp:227 |
| `phong_routing` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:9194 | build_compute.cpp:712 |
| `pond_order` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:6713 | build_outdoors.cpp:463 |
| `rack_filter_mesh` | shell fed it (now nothing feeds it) | studio_view_rack.cpp:769 | build_compute.cpp:1573 |
| `room_gate_knob` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:2579, studio_map_machine.cpp:2611 | build_timing.cpp:243 |
| `server_mail` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:3802 | build_offices.cpp:516 |
| `slime_card` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:9212 | build_compute.cpp:1352 |
| `slime_command` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:2891 | build_compute.cpp:1347 |
| `slime_frame` | shell fed it (now nothing feeds it) | studio_blueprint_machine.cpp:317 | build_compute.cpp:1348 |
| `source` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:423 | build_compute.cpp:874, build_offices.cpp:788 |
| `tv_dvi` | shell fed it (now nothing feeds it) | studio_blueprint_machine.cpp:420 | — |
| `tv_dvi_seated` | shell fed it (now nothing feeds it) | studio_blueprint_machine.cpp:424 | build_compute.cpp:973 |
| `video_cables` | shell fed it (now nothing feeds it) | studio_blueprint_machine.cpp:294 | build_compute.cpp:974 |
| `walk_edit` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:5125, studio_map_machine.cpp:8636 | build_walk.cpp:400 |
| `walk_order` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:8761 | build_walk.cpp:396 |
| `weather_vane` | shell fed it (now nothing feeds it) | studio_map_machine.cpp:6753 | build_outdoors.cpp:232 |
