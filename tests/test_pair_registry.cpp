#include "server/pairing/pair_registry.hpp"

#include <cassert>
#include <iostream>

int main() {
    using namespace vctl::server;

    CredentialMap credentials;
    credentials["controller_01"].role = EndpointRole::Controller;
    credentials["controller_01"].pair_id = "pair_01";
    credentials["vehicle_01"].role = EndpointRole::Vehicle;
    credentials["vehicle_01"].pair_id = "pair_01";
    credentials["controller_02"].role = EndpointRole::Controller;
    credentials["controller_02"].pair_id = "pair_02";
    credentials["vehicle_02"].role = EndpointRole::Vehicle;
    credentials["vehicle_02"].pair_id = "pair_02";
    PairRegistry pairs(credentials);

    // Chỉ có Controller: chưa đủ hai endpoint và không có nhầm cặp.
    assert(!pairs.attach("missing", 1));
    assert(!pairs.attach("controller_01", 0));
    assert(pairs.attach("controller_01", 101));
    assert(!pairs.attach("controller_01", 102));
    assert(!pairs.both_authenticated("pair_01"));
    assert(!pairs.counterpart("controller_01"));

    assert(pairs.attach("vehicle_02", 202));
    assert(!pairs.both_authenticated("pair_02"));
    assert(!pairs.both_authenticated("pair_01"));

    // Đủ cặp: tra đúng generation bên kia, tuyệt đối không cross-pair.
    assert(pairs.attach("vehicle_01", 201));
    assert(pairs.both_authenticated("pair_01"));
    assert(pairs.counterpart("controller_01") == 201);
    assert(pairs.counterpart("vehicle_01") == 101);
    assert(pairs.attach("controller_02", 102));
    assert(pairs.both_authenticated("pair_02"));
    assert(pairs.counterpart("controller_02") == 202);

    // Stale cleanup không được gỡ ownership của generation mới.
    assert(!pairs.detach("controller_01", 999));
    assert(pairs.both_authenticated("pair_01"));
    assert(pairs.detach("controller_01", 101));
    assert(!pairs.detach("controller_01", 101));
    assert(!pairs.both_authenticated("pair_01"));
    assert(pairs.attach("controller_01", 103));
    assert(!pairs.detach("controller_01", 101));
    assert(pairs.counterpart("vehicle_01") == 103);
    assert(pairs.both_authenticated("pair_01"));
    assert(pairs.both_authenticated("pair_02"));
    assert(pairs.detach("vehicle_01", 201));
    assert(!pairs.counterpart("controller_01"));
    assert(!pairs.both_authenticated("pair_01"));
    assert(pairs.both_authenticated("pair_02"));

    std::cout << "PASS M2-C registry: ownership, generation, two pairs, reconnect/isolation\n";
}
