## kmod.mon : Linux System Kernel Monitor

[![License: MIT](https://shields.io)](https://opensource.org)
![AI Assisted](https://shields.io)

A Linux kernel module that creates a virtual Ethernet sink interface (vnet_mon%d), attaches to the Linux input subsystem to track connected HID devices and hardware input events, and exposes combined network, system, PCI, and input telemetry via /proc/kmod_monitor.


### Features

* Virtual Network Sink (vnet_mon%d): Accepts outgoing packets (ndo_start_xmit), consumes sk_buff frames, reports 64-bit TX statistics via ndo_get_stats64 (compatible with ip -s link), and classifies IPv4 traffic into TCP, UDP, ICMP, and other protocols.
* Lock-Free / Cache-Local Per-CPU Counters: Uses alloc_percpu() with u64_stats_t and u64_stats_sync to avoid cross-CPU cache bouncing on the TX hot path while preventing torn 64-bit reads during aggregation.
* System & Scheduler Telemetry: Reports 1/5/15-minute load averages, process/runnable/thread counts (under rcu_read_lock()), total context switches, per-CPU NET_RX_SOFTIRQ and NET_TX_SOFTIRQ counts, and RAM/swap usage in MB.
* All Network Interfaces Snapshot: Iterates init_net devices under rcu_read_lock() to show link carrier state, MTU, and RX/TX bytes, packets, drops, and errors.
* PCI & GPU Inventory: Enumerates display adapters (PCI_BASE_CLASS_DISPLAY) including vendor/class names, PCI BDF address, driver name, power state, IRQ, and largest memory BAR in MB, followed by a full PCI bus scan.
* Input Device & Event Tracking: Registers an input_handler across input devices, maintains a mutex-protected list of connected devices (name, bustype, vendor, product), and counts non-EV_SYN input events atomically.


### Prerequisites

* Linux kernel 6.x (or compatible 5.x+)
* Build tools and kernel headers matching your running kernel:

    sudo apt update
    sudo apt install build-essential linux-headers-$(uname -r)


### Build

    $ git clone https://github.com/xxx/kmod.mon.git
    $ cd kmod.mon
    $ make   
    $ sudo insmod kmod_mon.ko # load the module into the kernel
    $ dmesg | tail -n 5 # Verify the module is loaded
    
    ... playing ...
    
    $ rmmod kmod_mon.ko # Remove the module from the kernel


### Usage

Bring up the virtual interface and generate traffic

    sudo ip link set vnet_mon0 up
    sudo ip addr add 10.99.0.1/24 dev vnet_mon0
    ping -c 4 10.99.0.2

Read aggregated system & network stats

    cat /proc/kmod_monitor
    ...

Check standard OS network statistics

    ip -s link show vnet_mon0

Run the included test script to compile, load kmod_mon.ko, bring up vnet_mon0, send sample ICMP/UDP traffic, read /proc/kmod_monitor, and unload the module on exit:

    chmod +x test_monitor.sh
    ./test_monitor.sh
    
kmod.mon outputs sections:
- Virtual Network Device (vnet_mon0): TX packets, TX bytes, and IPv4 protocol breakdown (TCP, UDP, ICMP, Other).
- System Statistics: Load average, active/runnable processes, total threads, context switches, NET_RX/NET_TX SoftIRQs, RAM, and swap.
- All Network Interfaces: Interface name, UP/DOWN carrier state, MTU, and RX/TX byte, packet, drop, and error counters.
- Video / GPU Devices (PCI): Display controllers with vendor/device IDs, bound driver, power state, IRQ, and largest memory BAR size in MB.
- All PCI Devices: Full PCI bus device list with class, vendor, IDs, driver, and power state, plus total count.
- Input Devices (Keyboards / Mice / HID): Total recorded non-EV_SYN hardware input events and connected input devices.


### Notes

* Virtual Sink Behavior: vnet_start_xmit() acts as a sink and frees/consumes transmitted sk_buffs (consume_skb(skb)); it does not forward packets to another interface or user space.
* IPv4 Header Inspection: Protocol breakdown inspects IPv4 packets where skb->protocol == htons(ETH_P_IP) and pskb_may_pull(skb, sizeof(struct iphdr)) succeeds; VLAN-tagged frames (ETH_P_8021Q), IPv6, and non-IP frames are counted under Other.
* Kernel API Compatibility: Targets modern Linux kernels (5.x/6.x proc_ops, u64_stats_sync, and ndo_get_stats64). Verify header/API compatibility if compiling against significantly older or newer kernel trees.

