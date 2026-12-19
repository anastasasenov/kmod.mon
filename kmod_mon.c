/**
 * kmod_mon
 *
 * Linux System Kernel Monitor
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/netdevice.h>
#include <linux/etherdevice.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/mm.h>
#include <linux/sched/signal.h>
#include <linux/sched/stat.h>
#include <linux/sched/cputime.h>
#include <linux/sched/loadavg.h>
#include <linux/kernel_stat.h>
#include <linux/ip.h>
#include <linux/in.h>
#include <linux/pci.h>
#include <linux/input.h>
#include <linux/slab.h>
#include <linux/mutex.h>
#include <linux/atomic.h>
#include <linux/percpu.h>
#include <linux/u64_stats_sync.h>
#include <linux/sched/loadavg.h>
#include <linux/rcupdate.h>


#define PROC_FILENAME "kmod_monitor"
#define DEV_NAME "vnet_mon%d"


static struct net_device *vnet_dev;
static struct proc_dir_entry *proc_entry;


/* Per-CPU statistics structure for the virtual network device */
struct vnet_pcpu_stats {

    u64_stats_t tx_packets;
    u64_stats_t tx_bytes;
    u64_stats_t tcp_packets;
    u64_stats_t udp_packets;
    u64_stats_t icmp_packets;
    u64_stats_t other_packets;
    struct u64_stats_sync syncp;
};

/* Private statistics structure for the virtual network device */
struct vnet_priv {

    struct vnet_pcpu_stats __percpu *pcpu_stats;
};

struct vnet_proto_totals {

    u64 tx_packets;
    u64 tx_bytes;
    u64 tcp_packets;
    u64 udp_packets;
    u64 icmp_packets;
    u64 other_packets;
};

/* Structure to track connected Input devices safely */
struct tracked_input_dev {

    struct list_head list;
    char name[64];
    u16 bustype;
    u16 vendor;
    u16 product;
};

static LIST_HEAD(input_dev_list);
static DEFINE_MUTEX(input_list_lock);
static atomic64_t total_input_events = ATOMIC64_INIT(0);

static void vnet_collect_totals(
    struct vnet_priv *priv,
    struct vnet_proto_totals *tot) {

    int cpu;

    memset(tot, 0, sizeof(*tot));

    for_each_possible_cpu(cpu) {
        const struct vnet_pcpu_stats *s = per_cpu_ptr(priv->pcpu_stats, cpu);
        unsigned int start;

        do {
            start = u64_stats_fetch_begin(&s->syncp);
            tot->tx_packets    += u64_stats_read(&s->tx_packets);
            tot->tx_bytes      += u64_stats_read(&s->tx_bytes);
            tot->tcp_packets   += u64_stats_read(&s->tcp_packets);
            tot->udp_packets   += u64_stats_read(&s->udp_packets);
            tot->icmp_packets  += u64_stats_read(&s->icmp_packets);
            tot->other_packets += u64_stats_read(&s->other_packets);
        } while (u64_stats_fetch_retry(&s->syncp, start));
    }
}

/* Helper to resolve common PCI Vendor IDs into readable names */
static const char *get_pci_vendor_name(
    u16 vendor_id) {

    switch (vendor_id) {
    case 0x10de:
        return "NVIDIA";
    case 0x1002:
        return "AMD/ATI";
    case 0x8086:
        return "Intel";
    case 0x1022:
        return "AMD";
    case 0x14e4:
        return "Broadcom";
    case 0x10ec:
        return "Realtek";
    case 0x144d:
        return "Samsung";
    case 0x15ad:
        return "VMware";
    case 0x1af4:
        return "Red Hat (VirtIO)";
    case 0x1234:
        return "QEMU/Bochs";
    default:
        return "Other Vendor";
    }
}

/* Helper to resolve PCI Base Class codes into human-readable categories */
static const char *get_pci_class_name(
    u8 base_class) {

    switch (base_class) {
    case PCI_BASE_CLASS_STORAGE:
        return "Storage (NVMe/SATA)";
    case PCI_BASE_CLASS_NETWORK:
        return "Network Controller";
    case PCI_BASE_CLASS_DISPLAY:
        return "Display / GPU";
    case PCI_BASE_CLASS_MULTIMEDIA:
        return "Multimedia / Audio";
    case PCI_BASE_CLASS_MEMORY:
        return "Memory Controller";
    case PCI_BASE_CLASS_BRIDGE:
        return "PCI/Host Bridge";
    case PCI_BASE_CLASS_COMMUNICATION:
        return "Communication";
    case PCI_BASE_CLASS_SYSTEM:
        return "System Peripheral";
    case PCI_BASE_CLASS_INPUT:
        return "Input Device";
    case PCI_BASE_CLASS_SERIAL:
        return "Serial Bus (USB/SMBus)";
    case PCI_BASE_CLASS_WIRELESS:
        return "Wireless Controller";
    case PCI_BASE_CLASS_SIGNAL_PROCESSING:
        return "Signal Processing";
    default:
        return "Other PCI Device";
    }
}

/* Input Handler Callbacks: Track connected keyboards, mice, and total events */
static void mon_input_event(
    struct input_handle *handle,
    unsigned int type,
    unsigned int code,
    int value) {

    /* Count real hardware events (ignore EV_SYN synchronization markers) */
    if (type != EV_SYN)
        atomic64_inc(&total_input_events);
}

static int mon_input_connect(
    struct input_handler *handler,
    struct input_dev *dev,
    const struct input_device_id *id) {

    struct input_handle *handle;
    struct tracked_input_dev *tdev;
    int error;

    tdev = kzalloc(sizeof(*tdev), GFP_KERNEL);
    if (!tdev)
        return -ENOMEM;

    strscpy(tdev->name, dev->name ? dev->name : "Unnamed Input", sizeof(tdev->name));
    tdev->bustype = dev->id.bustype;
    tdev->vendor  = dev->id.vendor;
    tdev->product = dev->id.product;

    handle = kzalloc(sizeof(*handle), GFP_KERNEL);
    if (!handle) {
        kfree(tdev);
        return -ENOMEM;
    }

    handle->dev = dev;
    handle->handler = handler;
    handle->name = "kmod_mon_input";
    handle->private = tdev;

    error = input_register_handle(handle);
    if (error)
        goto err_free_handle; /** @note !!! */

    error = input_open_device(handle);
    if (error)
        goto err_unreg_handle; /** @note !!! */

    mutex_lock(&input_list_lock);
    list_add_tail(&tdev->list, &input_dev_list);
    mutex_unlock(&input_list_lock);

    return 0;

err_unreg_handle:
    input_unregister_handle(handle);
err_free_handle:
    kfree(handle);
    kfree(tdev);
    return error;
}

static void mon_input_disconnect(
    struct input_handle *handle) {

    struct tracked_input_dev *tdev = handle->private;

    /* Stop receiving events before removing from list and freeing */
    input_close_device(handle);
    input_unregister_handle(handle);

    if (tdev) {
        mutex_lock(&input_list_lock);
        list_del(&tdev->list);
        mutex_unlock(&input_list_lock);
        kfree(tdev);
    }

    kfree(handle);
}

static const struct input_device_id mon_input_ids[] = {
    { .driver_info = 1 }, /* Match all input devices */
    { },
};

static struct input_handler mon_input_handler = {
    .event      = mon_input_event,
    .connect    = mon_input_connect,
    .disconnect = mon_input_disconnect,
    .name       = "kmod_mon_input_handler",
    .id_table   = mon_input_ids,
};

/* Called when a packet is transmitted through the virtual interface */
static netdev_tx_t vnet_start_xmit(
    struct sk_buff *skb,
    struct net_device *dev) {

    struct vnet_priv *priv = netdev_priv(dev);
    struct vnet_pcpu_stats *s = this_cpu_ptr(priv->pcpu_stats);
    unsigned int pkt_len = skb->len;

    u64_stats_update_begin(&s->syncp);
    u64_stats_inc(&s->tx_packets);
    u64_stats_add(&s->tx_bytes, pkt_len);

    /* Inspect Layer 3 / Layer 4 headers if this is an IPv4 packet */
    if (skb->protocol == htons(ETH_P_IP) && pskb_may_pull(skb, sizeof(struct iphdr))) {
        const struct iphdr *iph = ip_hdr(skb);

        switch (iph->protocol) {
        case IPPROTO_TCP:
            u64_stats_inc(&s->tcp_packets);
            break;
        case IPPROTO_UDP:
            u64_stats_inc(&s->udp_packets);
            break;
        case IPPROTO_ICMP:
            u64_stats_inc(&s->icmp_packets);
            break;
        default:
            u64_stats_inc(&s->other_packets);
            break;
        }
    } else {
        u64_stats_inc(&s->other_packets);
    }
    u64_stats_update_end(&s->syncp);

    /* Consume the skb since this device acts as a sink */
    consume_skb(skb);
    return NETDEV_TX_OK;
}

/* Return 64-bit network device statistics to the kernel (e.g., for `ip -s link`) */
static void vnet_get_stats64(
    struct net_device *dev,
    struct rtnl_link_stats64 *storage) {

    struct vnet_priv *priv = netdev_priv(dev);
    struct vnet_proto_totals tot;

    vnet_collect_totals(priv, &tot);
    storage->tx_packets = tot.tx_packets;
    storage->tx_bytes   = tot.tx_bytes;
}

static const struct net_device_ops vnet_netdev_ops = {
    .ndo_start_xmit  = vnet_start_xmit,
    .ndo_get_stats64 = vnet_get_stats64,
};

static void vnet_setup(
    struct net_device *dev) {

    ether_setup(dev);
    dev->netdev_ops = &vnet_netdev_ops;
    dev->flags |= IFF_NOARP;
    eth_hw_addr_random(dev);
}

static void monitor_thread_show(
    struct seq_file *m)
{
    struct task_struct *p, *t;

    seq_printf(m, "*** Context switches per thread ***\n");
    seq_puts(m, "TID\tTGID\tCOMM\t\tVOLUNTARY\tINVOLUNTARY\tTOTAL\n");

    rcu_read_lock();
    for_each_process_thread(p, t) {
        unsigned long vol = READ_ONCE(t->nvcsw);
        unsigned long invol = READ_ONCE(t->nivcsw);

        seq_printf(m, "%d\t%d\t%-15s\t%lu\t\t%lu\t\t%lu\n",
                   t->pid, t->tgid, t->comm, vol, invol, vol + invol);
    }
    seq_printf(m, "\n");
    rcu_read_unlock();
}

/* Generate combined network, system, and device statistics in /proc/kmod_monitor */
static int monitor_proc_show(
    struct seq_file *m,
    void *v) {

    struct sysinfo si;
    struct task_struct *task;
    struct net_device *dev;
    struct pci_dev *pdev = NULL;
    struct tracked_input_dev *tdev;
    unsigned long proc_count = 0;
    unsigned long runnable_count = 0;
    unsigned long thread_count = 0;
    /**unsigned long long total_ctxt = 0;*/
    unsigned long long net_rx_softirqs = 0;
    unsigned long long net_tx_softirqs = 0;
    /** unsigned long avnrun[3]; */
    u64 total_ram_mb, free_ram_mb, buffer_ram_mb;
    u64 total_swap_mb, free_swap_mb;
    int cpu, gpu_found = 0, pci_count = 0, input_count = 0;
    struct vnet_priv *priv = netdev_priv(vnet_dev);
    struct vnet_proto_totals vtot;

    /* 1. Memory & Swap information */
    si_meminfo(&si);
    total_ram_mb  = ((u64)si.totalram * si.mem_unit) / (1024ULL * 1024ULL);
    free_ram_mb   = ((u64)si.freeram * si.mem_unit) / (1024ULL * 1024ULL);
    buffer_ram_mb = ((u64)si.bufferram * si.mem_unit) / (1024ULL * 1024ULL);
    total_swap_mb = ((u64)si.totalswap * si.mem_unit) / (1024ULL * 1024ULL);
    free_swap_mb  = ((u64)si.freeswap * si.mem_unit) / (1024ULL * 1024ULL);

    /* 2. Count processes, runnable tasks, and threads under RCU lock */
    rcu_read_lock();
    for_each_process(task) {
        proc_count++;
        thread_count += get_nr_threads(task);
        if (task_is_running(task))
            runnable_count++;
    }
    rcu_read_unlock();

    /* 3. CPU Context switches, Load Average, and Network SoftIRQs */
    /** total_ctxt = nr_context_switches(); @note: not exported */
    /**get_avenrun(avenrun, FIXED_1 / 200, 0); @note: exported array avenrun */

    for_each_online_cpu(cpu) {
        net_rx_softirqs += kstat_softirqs_cpu(NET_RX_SOFTIRQ, cpu);
        net_tx_softirqs += kstat_softirqs_cpu(NET_TX_SOFTIRQ, cpu);
    }

    /* 4. Virtual Network Device Telemetry */
    vnet_collect_totals(priv, &vtot);
    seq_printf(m, "*** VIRTUAL NETWORK DEVICE (%s) ***\n", vnet_dev->name);
    seq_printf(m, "TX Packets: %llu | TX Bytes: %llu\n",
           vtot.tx_packets, vtot.tx_bytes);
    seq_printf(m, "TX Protocol Breakdown -> TCP: %llu | UDP: %llu | ICMP: %llu | Other: %llu\n\n",
           vtot.tcp_packets,
           vtot.udp_packets,
           vtot.icmp_packets,
           vtot.other_packets);

    /* 5. General System Telemetry */
    seq_printf(m, "*** SYSTEM STATISTICS ***\n");
    seq_printf(m, "Load Average (1/5/15m): %lu.%02lu, %lu.%02lu, %lu.%02lu\n",
           LOAD_INT(avenrun[0]), LOAD_FRAC(avenrun[0]),
           LOAD_INT(avenrun[1]), LOAD_FRAC(avenrun[1]),
           LOAD_INT(avenrun[2]), LOAD_FRAC(avenrun[2]));
    seq_printf(m, "Active processes:       %lu (Runnable: %lu)\n",
           proc_count, runnable_count);
    seq_printf(m, "Total threads:          %lu\n", thread_count);
    /** seq_printf(m, "Context switches:       %llu\n", total_ctxt); */
    seq_printf(m, "Network SoftIRQs:       RX: %llu | TX: %llu\n",
           net_rx_softirqs, net_tx_softirqs);
    seq_printf(m, "Total RAM:              %llu MB (Free: %llu MB | Buffers: %llu MB)\n",
           total_ram_mb, free_ram_mb, buffer_ram_mb);
    seq_printf(m, "Total Swap:             %llu MB (Free: %llu MB)\n\n",
           total_swap_mb, free_swap_mb);

    monitor_thread_show(m);

    /* 6. All System Network Interfaces */
    seq_printf(m, "*** ALL NETWORK INTERFACES ***\n");
    rcu_read_lock();
    for_each_netdev(&init_net, dev) {
        struct rtnl_link_stats64 temp_stats;
        const struct rtnl_link_stats64 *s = dev_get_stats(dev, &temp_stats);

        seq_printf(m, "%-12s | Link: %-4s | MTU: %-5u | RX: %llu B (%llu pkts, %llu drop) | TX: %llu B (%llu pkts, %llu err)\n",
               dev->name,
               netif_carrier_ok(dev) ? "UP" : "DOWN",
               dev->mtu,
               s->rx_bytes, s->rx_packets, s->rx_dropped,
               s->tx_bytes, s->tx_packets, s->tx_errors);
    }
    rcu_read_unlock();
    seq_printf(m, "\n");

    /* 7. Graphics / Display Adapters (PCI Class 0x03xxxx) */
    seq_printf(m, "*** VIDEO / GPU DEVICES (PCI) ***\n");
    while ((pdev = pci_get_base_class(PCI_BASE_CLASS_DISPLAY, pdev)) != NULL) {
        resource_size_t vram_bar_mb = 0;
        int bar;

        for (bar = 0; bar < PCI_STD_NUM_BARS; bar++) {
            if (pci_resource_flags(pdev, bar) & IORESOURCE_MEM) {
                resource_size_t len_mb = pci_resource_len(pdev, bar) / (1024ULL * 1024ULL);

                if (len_mb > vram_bar_mb)
                    vram_bar_mb = len_mb;
            }
        }

        seq_printf(m, "GPU %d [%s]: %s (0x%04x:0x%04x) | Driver: %s | Power: %s | IRQ: %d | Max Mem BAR: %llu MB\n",
               ++gpu_found,
               pci_name(pdev),
               get_pci_vendor_name(pdev->vendor),
               pdev->vendor,
               pdev->device,
               dev_driver_string(&pdev->dev),
               pci_power_name(pdev->current_state),
               pdev->irq,
               (u64)vram_bar_mb);
    }
    if (!gpu_found)
        seq_printf(m, "No PCI display controllers detected.\n");
    seq_printf(m, "\n");

    /* 8. All PCI Bus Devices (NVMe, USB, Network, Bridges, etc.) */
    seq_printf(m, "*** ALL PCI DEVICES ***\n");
    pdev = NULL;
    while ((pdev = pci_get_device(PCI_ANY_ID, PCI_ANY_ID, pdev)) != NULL) {
        u8 base_class = pdev->class >> 16;

        seq_printf(m, "[%s] %-22s | %-15s (0x%04x:0x%04x) | Driver: %-14s | Power: %s\n",
               pci_name(pdev),
               get_pci_class_name(base_class),
               get_pci_vendor_name(pdev->vendor),
               pdev->vendor,
               pdev->device,
               dev_driver_string(&pdev->dev),
               pci_power_name(pdev->current_state));
        pci_count++;
    }
    seq_printf(m, "Total PCI devices detected: %d\n\n", pci_count);

    /* 9. Connected Input / HID Devices & Event Telemetry */
    seq_printf(m, "*** INPUT DEVICES (KEYBOARDS / MICE / HID) ***\n");
    seq_printf(m, "Total hardware input events recorded: %lld\n",
           atomic64_read(&total_input_events));

    mutex_lock(&input_list_lock);
    list_for_each_entry(tdev, &input_dev_list, list) {
        seq_printf(m, "Input %d: %-35s | Bus: 0x%04x | ID: 0x%04x:0x%04x\n",
               ++input_count,
               tdev->name,
               tdev->bustype,
               tdev->vendor,
               tdev->product);
    }
    mutex_unlock(&input_list_lock);

    if (!input_count)
        seq_printf(m, "No active input devices registered.\n");

    /** monitor_thread_show(m); */

    return 0;
}

static int monitor_proc_open(
    struct inode *inode,
    struct file *file) {

    return single_open(file, monitor_proc_show, NULL);
}

static const struct proc_ops monitor_proc_ops = {
    .proc_open    = monitor_proc_open,
    .proc_read    = seq_read,
    .proc_lseek   = seq_lseek,
    .proc_release = single_release,
};

/* Module initialization */
static int __init kmod_mon_init(void)
{
    int ret, cpu;
    struct vnet_priv *priv;

    /* Allocate and register the virtual network interface */
    vnet_dev = alloc_netdev(sizeof(struct vnet_priv), DEV_NAME,
                   NET_NAME_UNKNOWN, vnet_setup);
    if (!vnet_dev)
        return -ENOMEM;

    priv = netdev_priv(vnet_dev);
    priv->pcpu_stats = alloc_percpu(struct vnet_pcpu_stats);
    if (!priv->pcpu_stats) {
        free_netdev(vnet_dev);
        return -ENOMEM;
    }

    for_each_possible_cpu(cpu) {
        struct vnet_pcpu_stats *s = per_cpu_ptr(priv->pcpu_stats, cpu);

        u64_stats_init(&s->syncp);
    }

    ret = register_netdev(vnet_dev);
    if (ret)
        goto err_free_pcpu; /** @note !!! */

    /* Register input handler to monitor connected HID devices */
    ret = input_register_handler(&mon_input_handler);
    if (ret)
        goto err_unreg_netdev; /** @note !!! */

    /* Create /proc/kmod_monitor */
    proc_entry = proc_create(PROC_FILENAME, 0444, NULL, &monitor_proc_ops);
    if (!proc_entry) {
        ret = -ENOMEM;
        goto err_unreg_input; /** @note !!! */
    }

    pr_info("kmod_monitor: Device %s and /proc/%s loaded.\n",
        vnet_dev->name, PROC_FILENAME);
    return 0;

err_unreg_input:
    input_unregister_handler(&mon_input_handler);
err_unreg_netdev:
    unregister_netdev(vnet_dev);
err_free_pcpu:
    free_percpu(priv->pcpu_stats);
    free_netdev(vnet_dev);
    return ret;
}

/* Module cleanup */
static void __exit kmod_mon_exit(void)
{
    struct vnet_priv *priv = netdev_priv(vnet_dev);

    proc_remove(proc_entry);
    input_unregister_handler(&mon_input_handler);
    unregister_netdev(vnet_dev);
    free_percpu(priv->pcpu_stats);
    free_netdev(vnet_dev);
    pr_info("kmod_monitor: Module unloaded.\n");
}

module_init(kmod_mon_init);
module_exit(kmod_mon_exit);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("Developer");
MODULE_DESCRIPTION("Virtual Network Device, System & Hardware Stats Monitor");
MODULE_VERSION("0.3");

