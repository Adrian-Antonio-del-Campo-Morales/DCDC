# Verification criteria

These criteria describe how the game will be evaluated once it is implemented.

| Area | Acceptance criterion |
| --- | --- |
| Procedural generation | Generate 10,000 floors. On each floor, verify that the player can reach every mandatory room and the boss from the entrance. |
| Determinism | Replay 1,000 action sequences. Each replay must reproduce the same simulation state when given the same initial conditions and seed. |
| Concurrency | Run the same simulation with 1, 2, and 4 threads under otherwise identical conditions. The results must be equivalent. |
| Synergies | Evaluate 1,000 combinations of items and abilities. Each must finish resolving and leave the game in a valid state. |
| Performance | Target a simulation update time below 16 ms with approximately 100 entities. The benchmark scenario and summary statistic are still to be decided. |
| Synchronization | Interrupt and restore the connection during a run. The client must recover the engine state and correctly apply subsequent updates. |
| Permanent progression | Earn a permanent upgrade and finish the run. Restart the game and verify that the upgrade is available in the next run. |
| Full run | Play through the browser flow in [Design and scope](design.md), from character selection to the final boss. |
