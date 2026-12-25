// Bluetooth LE on macOS, by CoreBluetooth. Compiled with ARC. The delegate runs
// on a queue of its own; a request starts something there and waits for it.

#include "platform/devices/backend.h"

#import <CoreBluetooth/CoreBluetooth.h>
#import <Foundation/Foundation.h>

#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>

namespace bro::platform::devices {
namespace {

Bytes bytesOf(id value) {
    if ([value isKindOfClass:[NSString class]]) value = [value dataUsingEncoding:NSUTF8StringEncoding];
    if ([value isKindOfClass:[NSNumber class]]) {
        const unsigned short n = [value unsignedShortValue];
        return {static_cast<uint8_t>(n), static_cast<uint8_t>(n >> 8)};
    }
    if (![value isKindOfClass:[NSData class]]) return {};
    NSData* data = value;
    const auto* p = static_cast<const uint8_t*>(data.bytes);
    return Bytes(p, p + data.length);
}

std::string uuidText(CBUUID* uuid) {
    std::string s = uuid.UUIDString.lowercaseString.UTF8String;
    if (s.size() == 4) s = "0000" + s;
    if (s.size() == 8) s += "-0000-1000-8000-00805f9b34fb";
    return s;
}

// What the delegate and those who wait share.
struct Shared {
    std::mutex mu;
    std::condition_variable cv;
    bool powered = false, unusable = false;  // the adapter
    bool done = false, cancelled = false, connected = false;
    NSError* error = nil;
    CBAttribute* reading = nil;
    std::map<void*, uint32_t> handles;  // characteristics
    std::function<void(DeviceInfo)> found;
    SinkPtr sink;

    void finish(NSError* e) {
        {
            const std::lock_guard lock(mu);
            done = true;
            error = e;
        }
        cv.notify_all();
    }
};

}  // namespace
}  // namespace bro::platform::devices

namespace devices = bro::platform::devices;

@interface BroCentral : NSObject <CBCentralManagerDelegate, CBPeripheralDelegate> {
@public
    std::shared_ptr<devices::Shared> shared;
}
@end

@implementation BroCentral

- (void)centralManagerDidUpdateState:(CBCentralManager*)central {
    {
        const std::lock_guard lock(shared->mu);
        shared->powered = central.state == CBManagerStatePoweredOn;
        shared->unusable = central.state == CBManagerStatePoweredOff || central.state == CBManagerStateUnsupported ||
                           central.state == CBManagerStateUnauthorized;
    }
    shared->cv.notify_all();
}

- (void)centralManager:(CBCentralManager*)central
    didDiscoverPeripheral:(CBPeripheral*)peripheral
        advertisementData:(NSDictionary<NSString*, id>*)said
                     RSSI:(NSNumber*)rssi {
    devices::DeviceInfo d;
    d.kind = devices::Kind::Bluetooth;
    d.id = peripheral.identifier.UUIDString.UTF8String;
    NSString* name = said[CBAdvertisementDataLocalNameKey] ?: peripheral.name;
    if (name) d.name = name.UTF8String;
    d.rssi = rssi.intValue;
    for (CBUUID* uuid in said[CBAdvertisementDataServiceUUIDsKey]) d.services.push_back(devices::uuidText(uuid));
    const devices::Bytes maker = devices::bytesOf(said[CBAdvertisementDataManufacturerDataKey]);
    if (maker.size() >= 2)
        d.manufacturerData[static_cast<uint16_t>(maker[0] | maker[1] << 8)] = devices::Bytes(maker.begin() + 2, maker.end());
    NSDictionary<CBUUID*, NSData*>* service = said[CBAdvertisementDataServiceDataKey];
    for (CBUUID* uuid in service) d.serviceData[devices::uuidText(uuid)] = devices::bytesOf(service[uuid]);
    if (shared->found) shared->found(std::move(d));
}

- (void)centralManager:(CBCentralManager*)central didConnectPeripheral:(CBPeripheral*)peripheral {
    {
        const std::lock_guard lock(shared->mu);
        shared->connected = true;
    }
    shared->finish(nil);
}

- (void)centralManager:(CBCentralManager*)central
    didFailToConnectPeripheral:(CBPeripheral*)peripheral
                         error:(NSError*)error {
    shared->finish(error ?: [NSError errorWithDomain:CBErrorDomain code:CBErrorConnectionFailed userInfo:nil]);
}

- (void)centralManager:(CBCentralManager*)central
    didDisconnectPeripheral:(CBPeripheral*)peripheral
                      error:(NSError*)error {
    if (shared->sink) shared->sink->lost(devices::networkError("the device has disconnected"));
    shared->finish([NSError errorWithDomain:CBErrorDomain code:CBErrorPeripheralDisconnected userInfo:nil]);
}

- (void)peripheral:(CBPeripheral*)p didDiscoverServices:(NSError*)error {
    shared->finish(error);
}
- (void)peripheral:(CBPeripheral*)p didDiscoverCharacteristicsForService:(CBService*)s error:(NSError*)error {
    shared->finish(error);
}
- (void)peripheral:(CBPeripheral*)p didDiscoverDescriptorsForCharacteristic:(CBCharacteristic*)c error:(NSError*)error {
    shared->finish(error);
}
- (void)peripheral:(CBPeripheral*)p didWriteValueForCharacteristic:(CBCharacteristic*)c error:(NSError*)error {
    shared->finish(error);
}
- (void)peripheral:(CBPeripheral*)p didWriteValueForDescriptor:(CBDescriptor*)d error:(NSError*)error {
    shared->finish(error);
}
- (void)peripheral:(CBPeripheral*)p didUpdateValueForDescriptor:(CBDescriptor*)d error:(NSError*)error {
    shared->finish(error);
}
- (void)peripheral:(CBPeripheral*)p
    didUpdateNotificationStateForCharacteristic:(CBCharacteristic*)c
                                          error:(NSError*)error {
    shared->finish(error);
}

// The answer to a read, or a notification.
- (void)peripheral:(CBPeripheral*)p didUpdateValueForCharacteristic:(CBCharacteristic*)c error:(NSError*)error {
    uint32_t handle = 0;
    {
        const std::lock_guard lock(shared->mu);
        if (shared->reading != c) {
            const auto at = shared->handles.find((__bridge void*)c);
            if (error || at == shared->handles.end()) return;
            handle = at->second;
        } else {
            shared->reading = nil;
        }
    }
    if (handle) shared->sink->data(devices::Packet{handle, devices::bytesOf(c.value)});
    else shared->finish(error);
}

@end

namespace bro::platform::devices {
namespace {

// The system ends a program that touches Bluetooth without saying in its
// Info.plist why, unless the user has already allowed it.
bool mayTouchBluetooth() {
    if (CBManager.authorization == CBManagerAuthorizationAllowedAlways) return true;
    return CBManager.authorization == CBManagerAuthorizationNotDetermined &&
           [NSBundle.mainBundle objectForInfoDictionaryKey:@"NSBluetoothAlwaysUsageDescription"] != nil;
}

Failure failureOf(NSError* error) {
    const bool refused = [error.domain isEqualToString:CBATTErrorDomain];
    const std::string said = error.localizedDescription.UTF8String ?: "";
    if (refused) return {"NotSupportedError", "the device refused the operation: " + said};
    return networkError("Bluetooth failed: " + said);
}

// A manager, its delegate and its queue.
struct Central {
    std::shared_ptr<Shared> shared = std::make_shared<Shared>();
    dispatch_queue_t queue = dispatch_queue_create("bro.bluetooth", DISPATCH_QUEUE_SERIAL);
    BroCentral* delegate = [BroCentral new];
    CBCentralManager* manager = nil;

    /// False when there is no Bluetooth that is on and allowed.
    bool start() {
        if (!mayTouchBluetooth()) return false;
        delegate->shared = shared;
        manager = [[CBCentralManager alloc] initWithDelegate:delegate
                                                       queue:queue
                                                     options:@{CBCentralManagerOptionShowPowerAlertKey : @NO}];
        std::unique_lock lock(shared->mu);
        // Long, for the user may be asked.
        shared->cv.wait_for(lock, std::chrono::seconds(60), [this] { return shared->powered || shared->unusable; });
        return shared->powered;
    }

    /// Do `begin` on the queue and wait for what it starts.
    Failure step(void (^begin)(), std::chrono::seconds most = std::chrono::seconds(30)) {
        {
            const std::lock_guard lock(shared->mu);
            shared->done = false;
            shared->error = nil;
        }
        dispatch_async(queue, begin);
        std::unique_lock lock(shared->mu);
        shared->cv.wait_for(lock, most, [this] { return shared->done || shared->cancelled; });
        if (shared->done) return shared->error ? failureOf(shared->error) : Failure{};
        shared->reading = nil;
        if (shared->cancelled) return {"AbortError", "the operation was aborted"};
        return networkError("the device did not answer");
    }
};

class MacBluetooth final : public Link {
public:
    MacBluetooth(std::unique_ptr<Central> central, CBPeripheral* peripheral)
        : central_(std::move(central)), peripheral_(peripheral) {}
    ~MacBluetooth() override {
        CBCentralManager* manager = central_->manager;
        CBPeripheral* peripheral = peripheral_;
        dispatch_sync(central_->queue, ^{
          peripheral.delegate = nil;
          manager.delegate = nil;
          [manager cancelPeripheralConnection:peripheral];
        });
    }

    void cancel() override {
        {
            const std::lock_guard lock(central_->shared->mu);
            central_->shared->cancelled = true;
        }
        central_->shared->cv.notify_all();
    }
    void resume() override {
        const std::lock_guard lock(central_->shared->mu);
        central_->shared->cancelled = false;
    }

    Reply run(const Request& r) override {
        @autoreleasepool {
            if (r.op == Op::Discover) return discover();
            const auto at = attributes_.find(r.a);
            if (at == attributes_.end()) return failed("NetworkError", "there is no such attribute");
            CBPeripheral* p = peripheral_;
            CBCharacteristic* c = [at->second isKindOfClass:[CBCharacteristic class]] ? (CBCharacteristic*)at->second : nil;
            CBDescriptor* d = c ? nil : (CBDescriptor*)at->second;
            NSData* bytes = [NSData dataWithBytes:r.bytes.data() length:r.bytes.size()];
            Reply reply;
            switch (r.op) {
                case Op::ReadValue: {
                    if (c) {
                        const std::lock_guard lock(central_->shared->mu);
                        central_->shared->reading = c;
                    }
                    reply.failure = central_->step(^{
                      if (c) [p readValueForCharacteristic:c];
                      else [p readValueForDescriptor:d];
                    });
                    if (!reply.failure) reply.bytes = bytesOf(c ? c.value : d.value);
                    return reply;
                }
                case Op::WriteValue: {
                    if (!c) {
                        reply.failure = central_->step(^{ [p writeValue:bytes forDescriptor:d]; });
                        return reply;
                    }
                    const bool acknowledged = r.b == kWriteWithResponse ||
                                              (r.b == kWriteEither && (c.properties & CBCharacteristicPropertyWrite));
                    if (acknowledged) {
                        reply.failure = central_->step(^{
                          [p writeValue:bytes forCharacteristic:c type:CBCharacteristicWriteWithResponse];
                        });
                        return reply;
                    }
                    for (int waited = 0; !p.canSendWriteWithoutResponse && waited < 1000; ++waited)
                        [NSThread sleepForTimeInterval:0.002];
                    dispatch_async(central_->queue, ^{
                      [p writeValue:bytes forCharacteristic:c type:CBCharacteristicWriteWithoutResponse];
                    });
                    return reply;
                }
                case Op::Subscribe:
                case Op::Unsubscribe: {
                    const BOOL on = r.op == Op::Subscribe;
                    if (!c) return unsupported();
                    reply.failure = central_->step(^{ [p setNotifyValue:on forCharacteristic:c]; });
                    return reply;
                }
                default: return unsupported();
            }
        }
    }

private:
    Reply discover() {
        Reply reply;
        if (!found_.empty()) {
            reply.text = found_;
            return reply;
        }
        CBPeripheral* p = peripheral_;
        reply.failure = central_->step(^{ [p discoverServices:nil]; });
        if (reply.failure) return reply;
        uint32_t last = 0;
        std::vector<GattService> services;
        std::map<void*, uint32_t> handles;
        for (CBService* s in p.services) {
            reply.failure = central_->step(^{ [p discoverCharacteristics:nil forService:s]; });
            if (reply.failure) return reply;
            GattService service;
            service.uuid = uuidText(s.UUID);
            service.primary = s.isPrimary;
            for (CBCharacteristic* c in s.characteristics) {
                reply.failure = central_->step(^{ [p discoverDescriptorsForCharacteristic:c]; });
                if (reply.failure) return reply;
                GattCharacteristic item;
                item.handle = ++last;
                item.uuid = uuidText(c.UUID);
                item.properties = static_cast<uint32_t>(c.properties) & 0xFF;
                attributes_[last] = c;
                handles[(__bridge void*)c] = last;
                for (CBDescriptor* d in c.descriptors) {
                    item.descriptors.push_back({++last, uuidText(d.UUID), {}});
                    attributes_[last] = d;
                }
                service.characteristics.push_back(std::move(item));
            }
            services.push_back(std::move(service));
        }
        {
            const std::lock_guard lock(central_->shared->mu);
            central_->shared->handles = std::move(handles);
        }
        reply.text = found_ = gattJson(services);
        return reply;
    }

    const std::unique_ptr<Central> central_;
    CBPeripheral* const peripheral_;
    std::map<uint32_t, CBAttribute*> attributes_;
    std::string found_;
};

class MacScan final : public Scan {
public:
    explicit MacScan(std::unique_ptr<Central> central) : central_(std::move(central)) {
        CBCentralManager* manager = central_->manager;
        dispatch_async(central_->queue, ^{ [manager scanForPeripheralsWithServices:nil options:nil]; });
    }
    ~MacScan() override {
        CBCentralManager* manager = central_->manager;
        dispatch_sync(central_->queue, ^{
          manager.delegate = nil;
          [manager stopScan];
        });
    }

private:
    const std::unique_ptr<Central> central_;
};

}  // namespace

bool bluetoothPresent() {
    @autoreleasepool {
        // Without asking the user, who is asked when something is looked for.
        return mayTouchBluetooth();
    }
}

std::unique_ptr<Scan> scanBluetooth(std::function<void(DeviceInfo)> found, Failure& why) {
    @autoreleasepool {
        auto central = std::make_unique<Central>();
        central->shared->found = std::move(found);
        if (central->start()) return std::make_unique<MacScan>(std::move(central));
        why = {"NotFoundError", "Bluetooth is not there, is off, or is not allowed to this program"};
        return nullptr;
    }
}

std::unique_ptr<Link> openBluetooth(const std::string& id, const SinkPtr& sink, Failure& why) {
    @autoreleasepool {
        auto central = std::make_unique<Central>();
        NSUUID* uuid = [[NSUUID alloc] initWithUUIDString:@(id.c_str())];
        if (!uuid || !central->start()) {
            why = networkError("the device is not there");
            return nullptr;
        }
        CBCentralManager* manager = central->manager;
        CBPeripheral* peripheral = [manager retrievePeripheralsWithIdentifiers:@[ uuid ]].firstObject;
        if (!peripheral) {
            why = networkError("the device is not there");
            return nullptr;
        }
        peripheral.delegate = central->delegate;
        why = central->step(^{ [manager connectPeripheral:peripheral options:nil]; });
        if (why) {
            dispatch_sync(central->queue, ^{ [manager cancelPeripheralConnection:peripheral]; });
            return nullptr;
        }
        {
            const std::lock_guard lock(central->shared->mu);
            central->shared->sink = sink;
        }
        return std::make_unique<MacBluetooth>(std::move(central), peripheral);
    }
}

}  // namespace bro::platform::devices
