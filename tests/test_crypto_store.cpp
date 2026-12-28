#include "test_helpers.hpp"

#include "core/crypto.hpp"
#include "core/models.hpp"
#include "core/store.hpp"

TEST_CASE("crypto_and_recovery_key") {
    auto k1 = aoni::generate_recovery_key();
    auto k2 = aoni::generate_recovery_key();
    REQUIRE(k1 != k2);
    REQUIRE(k1.rfind("AONI-", 0) == 0);
    std::string body = k1.substr(5);
    REQUIRE(body.find('0') == std::string::npos);
    REQUIRE(body.find('1') == std::string::npos);
    REQUIRE(body.find('O') == std::string::npos);
    REQUIRE(body.find('I') == std::string::npos);

    auto salt = aoni::random_bytes(32);
    auto key = aoni::pbkdf2_sha256(k1, salt, 10000);
    std::string msg = "Hello AES-256-GCM via Windows CNG!";
    auto enc = aoni::aes_gcm_encrypt(key, reinterpret_cast<const uint8_t*>(msg.data()), msg.size(), "aad-1");
    auto dec = aoni::aes_gcm_decrypt(key, enc.data(), enc.size(), "aad-1");
    REQUIRE(std::string(dec.begin(), dec.end()) == msg);

    // Tampering must fail authentication
    enc.back() ^= 0xFF;
    CHECK_THROWS((void)aoni::aes_gcm_decrypt(key, enc.data(), enc.size(), "aad-1"));
}

TEST_CASE("store_crud_and_export") {
    auto store = aoni::Store::open_in_memory();
    aoni::RepositoryConfig r;
    r.id = "r1";
    r.name = "LocalE";
    r.path = R"(E:\AoniBackup)";
    r.zstd_level = 3;
    r.min_free_bytes = 1024 * 1024;
    r.created_at = aoni::now_utc_iso();
    store.upsert_repository(r);
    auto got = store.get_repository("LocalE");
    REQUIRE(got.has_value());
    REQUIRE(got->id == "r1");

    aoni::TaskConfig t;
    t.id = "t1";
    t.name = "Sistemas";
    t.sources = {R"(C:\sistemas)"};
    t.repository_ids = {"r1"};
    t.created_at = r.created_at;
    t.updated_at = r.created_at;
    store.upsert_task(t);
    REQUIRE(store.get_task("Sistemas").has_value());

    auto bundle = store.export_config();
    REQUIRE(bundle.repositories.size() == 1);
    REQUIRE(bundle.tasks.size() == 1);
    REQUIRE(bundle.sha256.size() == 64);
}

TEST_CASE("task JSON does not emit unused follow_symlinks and tolerates legacy JSON") {
    aoni::TaskConfig t;
    t.id = "t-sym";
    t.name = "LegacySym";
    t.sources = {R"(C:\data)"};
    t.repository_ids = {"r1"};
    auto j = aoni::to_json_task(t);
    CHECK(!j.contains("follow_symlinks"));

    j["follow_symlinks"] = true;
    CHECK_NOTHROW((void)aoni::from_json_task(j));
}
