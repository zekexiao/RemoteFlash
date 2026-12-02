#include <winsock2.h>
#include <ws2ipdef.h>
#include <windows.h>

#include <iphlpapi.h>

#include <utility>

#include "network_monitor.h"

namespace {

void CALLBACK interfaceChanged(PVOID context, PMIB_IPINTERFACE_ROW, MIB_NOTIFICATION_TYPE) {
    static_cast<NetworkMonitor*>(context)->notify();
}

}  // namespace

NetworkMonitor::NetworkMonitor(std::function<void()> onChanged) : onChanged_(std::move(onChanged)) {
    if (!NotifyIpInterfaceChange(AF_UNSPEC, &interfaceChanged, this, FALSE, &handle_))
        handle_ = nullptr;
}

NetworkMonitor::~NetworkMonitor() {
    if (handle_) {
        CancelMibChangeNotify2(handle_);
        handle_ = nullptr;
    }
}
