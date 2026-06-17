# Smart Manufacturing LineSimulator

A concurrent, multi-process factory pipeline simulation written in C for Linux/WSL environments. This project models an automated production assembly floor using low-level kernel abstractions, POSIX Inter-Process Communication (IPC), and real-time synchronization.


## 1. Project Architecture

The system splits production across five fully concurrent, independent operating system stages to ensure true parallel execution:

* **Orchestrator Process (`main.c`):** Handles initialization, forks child processes, monitors lifecycles, and manages structural cleanup.
* **Pipeline Workers (`stages.c`):** Four decoupled stage loops (**Ingestion**, **Assembly**, **Quality Control**, **Packaging**) communicating via non-blocking conveyor belts.
* **UI Dashboard (`dashboard.c`):** An independent visual rendering engine built using `ncurses` that pulls data snapshots under semaphore mutual exclusion.


## 2. Environment Setup & Prerequisites

Ensure your Ubuntu/WSL environment has the necessary compiler utilities and `ncurses` development library headers installed:

```bash
# Update local package definitions
sudo apt update

# Install build tools and UI development headers
sudo apt install -y build-essential libncurses-dev

#Navigate to the workspace directory
cd ~/osproject

# Elevate the kernel message threshold limit to 50 using a high-privilege pipe redirect
echo 50 | sudo tee /proc/sys/fs/mqueue/msg_max

# Wipe out any previous builds or dead IPC allocations
make clean

# Compile all source dependencies and link the final binary
make

# Run the simulator (Maximize your terminal first for smooth visual boxes)
./smfg

Runtime User Controls:

    Q or q: Notifies the orchestrator to halt worker processes and exit safely.

    Ctrl + C: Triggers system interrupt signal handlers to purge IPC tools before an abrupt exit.

Kernel Performance Testing (Message Queue Limits)

POSIX message queues have strict kernel ceilings regarding maximum message counts (defaulting to 10 max per queue). To stress-test high-throughput boundaries, you can adjust kernel thresholds using the tee pipeline redirection:
Bash

# View the current OS global message limit per queue
cat /proc/sys/fs/mqueue/msg_max

# Elevate the kernel queue message ceiling to 50
echo 50 | sudo tee /proc/sys/fs/mqueue/msg_max

# Verify that the kernel successfully registered the change
cat /proc/sys/fs/mqueue/msg_max

5. Troubleshooting & Resource Auditing

If an unhandled exception or crash orphans child processes, resources can remain locked in memory. Run these routines to inspect and clean up residual footprints.
Step A: Audit Virtual System Links
Bash

# Check for abandoned POSIX message queue nodes
ls -la /dev/mqueue/

# Check for abandoned shared memory segments
ls -la /dev/shm/

Step B: Manual Purge Sequence
Bash

# Remove stale message queue allocations
rm -f /dev/mqueue/smfg_*

# Remove stale shared memory blocks
rm -f /dev/shm/smfg_state

# Remove stale synchronization semaphore anchors
rm -f /dev/shm/sem.smfg_mutex
