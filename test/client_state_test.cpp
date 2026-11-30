/*
 * Copyright (C) 2026 Codership Oy <info@codership.com>
 *
 * This file is part of wsrep-lib.
 *
 * Wsrep-lib is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 2 of the License, or
 * (at your option) any later version.
 *
 * Wsrep-lib is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with wsrep-lib.  If not, see <https://www.gnu.org/licenses/>.
 */

/*
 * Unit tests for client_state methods which set, keep or clear
 * current_error() and current_error_status().
 *
 * Note: poll_enter_toi() sleeps 300 ms between retries on certification
 * and connection failures. The tests which exercise retrying are
 * constructed so that they take a bounded number of retries even if
 * the retry/timeout logic is broken (see enter_toi_fail_count_ in
 * mock_provider), so that a regression shows up as a failed check
 * and not as a hang.
 */

#include "wsrep/client_state.hpp"

#include "client_state_fixture.hpp"

#include <boost/test/unit_test.hpp>

#include <chrono>

namespace
{
    // Number of failing enter_toi() calls after which the mock provider
    // starts to succeed. Guarantees that the tests below terminate
    // even if poll_enter_toi() fails to honor the deadline.
    const size_t toi_safety_net(5);

    struct client_state_error_fixture : public replicating_client_fixture_sync_rm
    {
        client_state_error_fixture()
            : replicating_client_fixture_sync_rm()
            , keys()
            , buf("toi", 3)
        {
            wsrep::key key(wsrep::key::exclusive);
            key.append_key_part("k1", 2);
            keys.push_back(key);
        }

        std::chrono::time_point<wsrep::clock> after(int ms) const
        {
            return (wsrep::clock::now() + std::chrono::milliseconds(ms));
        }

        void check_error(enum wsrep::client_error error,
                         enum wsrep::provider::status status =
                         wsrep::provider::success) const
        {
            BOOST_CHECK_EQUAL(wsrep::to_c_string(cc.current_error()),
                              wsrep::to_c_string(error));
            BOOST_CHECK_EQUAL(cc.current_error_status(), status);
        }

        // Run the command end hooks which are expected to clear the error
        // unless it is kept.
        void end_command()
        {
            cc.after_command_before_result();
            cc.after_command_after_result();
        }

        wsrep::key_array keys;
        wsrep::const_buffer buf;
    };
}

///////////////////////////////////////////////////////////////////////////////
//                           Initial state, reset                            //
///////////////////////////////////////////////////////////////////////////////

BOOST_FIXTURE_TEST_CASE(client_state_error_initial,
                        client_state_error_fixture)
{
    check_error(wsrep::e_success);
}

BOOST_FIXTURE_TEST_CASE(client_state_error_reset_error,
                        client_state_error_fixture)
{
    sc.provider().certify_result_ = wsrep::provider::error_certification_failed;
    BOOST_REQUIRE(cc.enter_toi_local(keys, buf) == 1);
    BOOST_REQUIRE(cc.current_error() == wsrep::e_deadlock_error);
    cc.reset_error();
    BOOST_REQUIRE(cc.current_error() == wsrep::e_success);
    // Once reset, a new error can be set again.
    BOOST_REQUIRE(cc.sync_wait(0) == 1);
    BOOST_REQUIRE(cc.current_error() == wsrep::e_not_supported_error);
}

///////////////////////////////////////////////////////////////////////////////
//                                sync_wait                                  //
///////////////////////////////////////////////////////////////////////////////

BOOST_FIXTURE_TEST_CASE(client_state_error_sync_wait_success,
                        client_state_error_fixture)
{
    sc.provider().causal_read_result_ = wsrep::provider::success;
    BOOST_REQUIRE(cc.sync_wait(0) == 0);
    check_error(wsrep::e_success);
}

BOOST_FIXTURE_TEST_CASE(client_state_error_sync_wait_not_implemented,
                        client_state_error_fixture)
{
    sc.provider().causal_read_result_ = wsrep::provider::error_not_implemented;
    BOOST_REQUIRE(cc.sync_wait(0) == 1);
    // Provider status is not recorded for this error.
    check_error(wsrep::e_not_supported_error);
}

BOOST_FIXTURE_TEST_CASE(client_state_error_sync_wait_timeout,
                        client_state_error_fixture)
{
    sc.provider().causal_read_result_ = wsrep::provider::error_connection_failed;
    BOOST_REQUIRE(cc.sync_wait(0) == 1);
    check_error(wsrep::e_timeout_error);
}

///////////////////////////////////////////////////////////////////////////////
//                      enter_toi_local() / poll_enter_toi()                 //
///////////////////////////////////////////////////////////////////////////////

BOOST_FIXTURE_TEST_CASE(client_state_error_toi_success,
                        client_state_error_fixture)
{
    BOOST_REQUIRE(cc.enter_toi_local(keys, buf) == 0);
    BOOST_REQUIRE(cc.in_toi());
    check_error(wsrep::e_success);
    wsrep::mutable_buffer err;
    BOOST_REQUIRE(cc.leave_toi_local(err) == 0);
    check_error(wsrep::e_success);
}

// Certification failure is reported as deadlock error along with the
// provider status. Without a deadline there is only one attempt.
BOOST_FIXTURE_TEST_CASE(client_state_error_toi_cert_failure_no_deadline,
                        client_state_error_fixture)
{
    sc.provider().certify_result_ = wsrep::provider::error_certification_failed;
    BOOST_REQUIRE(cc.enter_toi_local(keys, buf) == 1);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() == 1);
    BOOST_REQUIRE(cc.in_toi() == false);
    BOOST_REQUIRE(cc.mode() == wsrep::client_state::m_local);
    check_error(wsrep::e_deadlock_error,
                wsrep::provider::error_certification_failed);
    // Deadlock error makes after_statement() ask for a retry
    BOOST_REQUIRE(cc.after_statement() == 1);
}

// Retry when the deadline is in the future and the failure goes away.
BOOST_FIXTURE_TEST_CASE(client_state_error_toi_cert_failure_retry_success,
                        client_state_error_fixture)
{
    sc.provider().certify_result_ = wsrep::provider::error_certification_failed;
    sc.provider().enter_toi_fail_count_ = 1;
    BOOST_REQUIRE(cc.enter_toi_local(keys, buf, after(10000)) == 0);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() == 2);
    BOOST_REQUIRE(cc.in_toi());
    check_error(wsrep::e_success);
}

BOOST_FIXTURE_TEST_CASE(client_state_error_toi_conn_failure_retry_success,
                        client_state_error_fixture)
{
    sc.provider().certify_result_ = wsrep::provider::error_connection_failed;
    sc.provider().enter_toi_fail_count_ = 1;
    BOOST_REQUIRE(cc.enter_toi_local(keys, buf, after(10000)) == 0);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() == 2);
    BOOST_REQUIRE(cc.in_toi());
    check_error(wsrep::e_success);
}

// The deadline has passed already: the first attempt is the only one.
// This is the case that catches inverted deadline logic in
// poll_enter_toi(): the deadline would never be seen as expired and
// the call would keep retrying until the failure goes away.
//
// Certification failure is reported as deadlock error even if the deadline
// has passed, connection failure is reported as timeout.
BOOST_FIXTURE_TEST_CASE(client_state_error_toi_cert_failure_deadline_passed,
                        client_state_error_fixture)
{
    sc.provider().certify_result_ = wsrep::provider::error_certification_failed;
    sc.provider().enter_toi_fail_count_ = toi_safety_net;
    BOOST_REQUIRE(cc.enter_toi_local(keys, buf, after(-1000)) == 1);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() == 1);
    BOOST_REQUIRE(cc.in_toi() == false);
    check_error(wsrep::e_deadlock_error,
                wsrep::provider::error_certification_failed);
}

BOOST_FIXTURE_TEST_CASE(client_state_error_toi_conn_failure_deadline_passed,
                        client_state_error_fixture)
{
    sc.provider().certify_result_ = wsrep::provider::error_connection_failed;
    sc.provider().enter_toi_fail_count_ = toi_safety_net;
    BOOST_REQUIRE(cc.enter_toi_local(keys, buf, after(-1000)) == 1);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() == 1);
    check_error(wsrep::e_timeout_error);
}

// Without a deadline there is a single attempt, and a connection failure
// is reported as timeout. The DBMS relies on this to report a node which is
// not in primary component (galera_split_brain) as lock wait timeout.
BOOST_FIXTURE_TEST_CASE(client_state_error_toi_conn_failure_no_deadline,
                        client_state_error_fixture)
{
    sc.provider().certify_result_ = wsrep::provider::error_connection_failed;
    sc.provider().enter_toi_fail_count_ = toi_safety_net;
    BOOST_REQUIRE(cc.enter_toi_local(keys, buf) == 1);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() == 1);
    BOOST_REQUIRE(cc.in_toi() == false);
    check_error(wsrep::e_timeout_error);
}

// Size exceeded error is never retried, whatever the deadline, and is
// reported as such along with the provider status.
BOOST_FIXTURE_TEST_CASE(client_state_error_toi_size_exceeded_no_deadline,
                        client_state_error_fixture)
{
    sc.provider().certify_result_ = wsrep::provider::error_size_exceeded;
    sc.provider().enter_toi_fail_count_ = toi_safety_net;
    BOOST_REQUIRE(cc.enter_toi_local(keys, buf) == 1);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() == 1);
    BOOST_REQUIRE(cc.in_toi() == false);
    BOOST_REQUIRE(cc.mode() == wsrep::client_state::m_local);
    check_error(wsrep::e_size_exceeded_error,
                wsrep::provider::error_size_exceeded);
    // Not a deadlock: no retry is requested
    BOOST_REQUIRE(cc.after_statement() == 0);
}

BOOST_FIXTURE_TEST_CASE(client_state_error_toi_size_exceeded_deadline,
                        client_state_error_fixture)
{
    sc.provider().certify_result_ = wsrep::provider::error_size_exceeded;
    sc.provider().enter_toi_fail_count_ = toi_safety_net;
    BOOST_REQUIRE(cc.enter_toi_local(keys, buf, after(10000)) == 1);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() == 1);
    check_error(wsrep::e_size_exceeded_error,
                wsrep::provider::error_size_exceeded);
}

BOOST_FIXTURE_TEST_CASE(client_state_error_toi_size_exceeded_deadline_passed,
                        client_state_error_fixture)
{
    sc.provider().certify_result_ = wsrep::provider::error_size_exceeded;
    sc.provider().enter_toi_fail_count_ = toi_safety_net;
    BOOST_REQUIRE(cc.enter_toi_local(keys, buf, after(-1000)) == 1);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() == 1);
    check_error(wsrep::e_size_exceeded_error,
                wsrep::provider::error_size_exceeded);
}

// The deadline is in the future but expires while retrying.
BOOST_FIXTURE_TEST_CASE(client_state_error_toi_cert_failure_deadline_expires,
                        client_state_error_fixture)
{
    sc.provider().certify_result_ = wsrep::provider::error_certification_failed;
    sc.provider().enter_toi_fail_count_ = toi_safety_net;
    BOOST_REQUIRE(cc.enter_toi_local(keys, buf, after(500)) == 1);
    // Retries happen every 300ms, so the attempts must stop well before
    // the safety net kicks in.
    BOOST_REQUIRE(sc.provider().enter_toi_calls() >= 1);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() < toi_safety_net);
    BOOST_REQUIRE(cc.in_toi() == false);
    check_error(wsrep::e_deadlock_error,
                wsrep::provider::error_certification_failed);
}

BOOST_FIXTURE_TEST_CASE(client_state_error_toi_conn_failure_deadline_expires,
                        client_state_error_fixture)
{
    sc.provider().certify_result_ = wsrep::provider::error_connection_failed;
    sc.provider().enter_toi_fail_count_ = toi_safety_net;
    BOOST_REQUIRE(cc.enter_toi_local(keys, buf, after(500)) == 1);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() >= 1);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() < toi_safety_net);
    BOOST_REQUIRE(cc.in_toi() == false);
    check_error(wsrep::e_timeout_error);
}

// An error which is not retried is reported as an error during commit
// with the provider status if the deadline has not passed.
BOOST_FIXTURE_TEST_CASE(client_state_error_toi_provider_failure,
                        client_state_error_fixture)
{
    sc.provider().certify_result_ = wsrep::provider::error_provider_failed;
    sc.provider().enter_toi_fail_count_ = toi_safety_net;
    BOOST_REQUIRE(cc.enter_toi_local(keys, buf, after(10000)) == 1);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() == 1);
    check_error(wsrep::e_error_during_commit,
                wsrep::provider::error_provider_failed);
}

// Interrupted client stops retrying even if the deadline is far away.
BOOST_FIXTURE_TEST_CASE(client_state_error_toi_cert_failure_interrupted,
                        client_state_error_fixture)
{
    sc.provider().certify_result_ = wsrep::provider::error_certification_failed;
    sc.provider().enter_toi_fail_count_ = toi_safety_net;
    cc.killed_before_certify_ = true;
    BOOST_REQUIRE(cc.enter_toi_local(keys, buf, after(10000)) == 1);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() == 1);
    check_error(wsrep::e_deadlock_error,
                wsrep::provider::error_certification_failed);
}

BOOST_FIXTURE_TEST_CASE(client_state_error_toi_conn_failure_interrupted,
                        client_state_error_fixture)
{
    sc.provider().certify_result_ = wsrep::provider::error_connection_failed;
    sc.provider().enter_toi_fail_count_ = toi_safety_net;
    cc.killed_before_certify_ = true;
    BOOST_REQUIRE(cc.enter_toi_local(keys, buf, after(10000)) == 1);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() == 1);
    check_error(wsrep::e_error_during_commit,
                wsrep::provider::error_connection_failed);
}

///////////////////////////////////////////////////////////////////////////////
//                                   NBO                                     //
///////////////////////////////////////////////////////////////////////////////

BOOST_FIXTURE_TEST_CASE(client_state_error_nbo_success,
                        client_state_error_fixture)
{
    wsrep::mutable_buffer err;
    BOOST_REQUIRE(cc.begin_nbo_phase_one(keys, buf) == 0);
    BOOST_REQUIRE(cc.mode() == wsrep::client_state::m_nbo);
    BOOST_REQUIRE(cc.end_nbo_phase_one(err) == 0);
    BOOST_REQUIRE(cc.begin_nbo_phase_two(keys) == 0);
    BOOST_REQUIRE(cc.end_nbo_phase_two(err) == 0);
    BOOST_REQUIRE(cc.mode() == wsrep::client_state::m_local);
    check_error(wsrep::e_success);
}

BOOST_FIXTURE_TEST_CASE(client_state_error_nbo_phase_one_cert_failure,
                        client_state_error_fixture)
{
    sc.provider().certify_result_ = wsrep::provider::error_certification_failed;
    BOOST_REQUIRE(cc.begin_nbo_phase_one(keys, buf) == 1);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() == 1);
    BOOST_REQUIRE(cc.mode() == wsrep::client_state::m_local);
    check_error(wsrep::e_deadlock_error,
                wsrep::provider::error_certification_failed);
}

BOOST_FIXTURE_TEST_CASE(client_state_error_nbo_phase_one_deadline_passed,
                        client_state_error_fixture)
{
    sc.provider().certify_result_ = wsrep::provider::error_certification_failed;
    sc.provider().enter_toi_fail_count_ = toi_safety_net;
    // Certification failure is reported as deadlock whatever the
    // deadline, but the deadline must not cause endless retrying.
    BOOST_REQUIRE(cc.begin_nbo_phase_one(keys, buf, after(-1000)) == 1);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() == 1);
    check_error(wsrep::e_deadlock_error,
                wsrep::provider::error_certification_failed);
}

BOOST_FIXTURE_TEST_CASE(client_state_error_nbo_phase_one_conn_failure,
                        client_state_error_fixture)
{
    sc.provider().certify_result_ = wsrep::provider::error_connection_failed;
    sc.provider().enter_toi_fail_count_ = toi_safety_net;
    BOOST_REQUIRE(cc.begin_nbo_phase_one(keys, buf, after(-1000)) == 1);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() == 1);
    BOOST_REQUIRE(cc.mode() == wsrep::client_state::m_local);
    check_error(wsrep::e_timeout_error);
}

BOOST_FIXTURE_TEST_CASE(client_state_error_nbo_phase_one_conn_failure_no_deadline,
                        client_state_error_fixture)
{
    sc.provider().certify_result_ = wsrep::provider::error_connection_failed;
    sc.provider().enter_toi_fail_count_ = toi_safety_net;
    BOOST_REQUIRE(cc.begin_nbo_phase_one(keys, buf) == 1);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() == 1);
    BOOST_REQUIRE(cc.mode() == wsrep::client_state::m_local);
    check_error(wsrep::e_timeout_error);
}

BOOST_FIXTURE_TEST_CASE(client_state_error_nbo_phase_one_size_exceeded,
                        client_state_error_fixture)
{
    sc.provider().certify_result_ = wsrep::provider::error_size_exceeded;
    sc.provider().enter_toi_fail_count_ = toi_safety_net;
    BOOST_REQUIRE(cc.begin_nbo_phase_one(keys, buf) == 1);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() == 1);
    BOOST_REQUIRE(cc.mode() == wsrep::client_state::m_local);
    check_error(wsrep::e_size_exceeded_error,
                wsrep::provider::error_size_exceeded);

    cc.reset_error();
    BOOST_REQUIRE(cc.begin_nbo_phase_one(keys, buf, after(10000)) == 1);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() == 2);
    BOOST_REQUIRE(cc.mode() == wsrep::client_state::m_local);
    check_error(wsrep::e_size_exceeded_error,
                wsrep::provider::error_size_exceeded);
}

BOOST_FIXTURE_TEST_CASE(client_state_error_nbo_phase_two_size_exceeded,
                        client_state_error_fixture)
{
    wsrep::mutable_buffer err;
    BOOST_REQUIRE(cc.begin_nbo_phase_one(keys, buf) == 0);
    BOOST_REQUIRE(cc.end_nbo_phase_one(err) == 0);
    check_error(wsrep::e_success);

    sc.provider().certify_result_ = wsrep::provider::error_size_exceeded;
    sc.provider().enter_toi_fail_count_ = 1 + toi_safety_net;
    const size_t calls_before(sc.provider().enter_toi_calls());
    BOOST_REQUIRE(cc.begin_nbo_phase_two(keys, after(10000)) == 1);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() == calls_before + 1);
    // NBO is abandoned if phase two cannot be started
    BOOST_REQUIRE(cc.mode() == wsrep::client_state::m_local);
    check_error(wsrep::e_size_exceeded_error,
                wsrep::provider::error_size_exceeded);
}

BOOST_FIXTURE_TEST_CASE(client_state_error_nbo_end_phase_one_failure,
                        client_state_error_fixture)
{
    wsrep::mutable_buffer err;
    BOOST_REQUIRE(cc.begin_nbo_phase_one(keys, buf) == 0);
    sc.provider().leave_toi_result_ = wsrep::provider::error_provider_failed;
    BOOST_REQUIRE(cc.end_nbo_phase_one(err) == 1);
    check_error(wsrep::e_error_during_commit,
                wsrep::provider::error_provider_failed);
}

BOOST_FIXTURE_TEST_CASE(client_state_error_nbo_phase_two_failure,
                        client_state_error_fixture)
{
    wsrep::mutable_buffer err;
    BOOST_REQUIRE(cc.begin_nbo_phase_one(keys, buf) == 0);
    BOOST_REQUIRE(cc.end_nbo_phase_one(err) == 0);
    check_error(wsrep::e_success);

    sc.provider().certify_result_ = wsrep::provider::error_provider_failed;
    sc.provider().enter_toi_fail_count_ = toi_safety_net;
    BOOST_REQUIRE(cc.begin_nbo_phase_two(keys) == 1);
    // NBO is abandoned if phase two cannot be started
    BOOST_REQUIRE(cc.mode() == wsrep::client_state::m_local);
    check_error(wsrep::e_interrupted_error,
                wsrep::provider::error_provider_failed);
}

BOOST_FIXTURE_TEST_CASE(client_state_error_nbo_phase_two_deadline_passed,
                        client_state_error_fixture)
{
    wsrep::mutable_buffer err;
    BOOST_REQUIRE(cc.begin_nbo_phase_one(keys, buf) == 0);
    BOOST_REQUIRE(cc.end_nbo_phase_one(err) == 0);

    sc.provider().certify_result_ = wsrep::provider::error_certification_failed;
    sc.provider().enter_toi_fail_count_ = 1 + toi_safety_net;
    const size_t calls_before(sc.provider().enter_toi_calls());
    BOOST_REQUIRE(cc.begin_nbo_phase_two(keys, after(-1000)) == 1);
    BOOST_REQUIRE(sc.provider().enter_toi_calls() == calls_before + 1);
    BOOST_REQUIRE(cc.mode() == wsrep::client_state::m_local);
    // Unlike enter_toi_local(), the provider status is recorded with
    // the timeout in phase two.
    check_error(wsrep::e_timeout_error,
                wsrep::provider::error_certification_failed);
}

BOOST_FIXTURE_TEST_CASE(client_state_error_nbo_end_phase_two_failure,
                        client_state_error_fixture)
{
    wsrep::mutable_buffer err;
    BOOST_REQUIRE(cc.begin_nbo_phase_one(keys, buf) == 0);
    BOOST_REQUIRE(cc.end_nbo_phase_one(err) == 0);
    BOOST_REQUIRE(cc.begin_nbo_phase_two(keys) == 0);
    sc.provider().leave_toi_result_ = wsrep::provider::error_provider_failed;
    BOOST_REQUIRE(cc.end_nbo_phase_two(err) == 1);
    BOOST_REQUIRE(cc.mode() == wsrep::client_state::m_local);
    check_error(wsrep::e_error_during_commit,
                wsrep::provider::error_provider_failed);
}

///////////////////////////////////////////////////////////////////////////////
//                  Error lifetime over command boundaries                   //
///////////////////////////////////////////////////////////////////////////////

// Error and provider status are both cleared at the end of command if
// there is no active transaction.
BOOST_FIXTURE_TEST_CASE(client_state_error_cleared_after_command,
                        client_state_error_fixture)
{
    sc.provider().certify_result_ = wsrep::provider::error_certification_failed;
    BOOST_REQUIRE(cc.enter_toi_local(keys, buf) == 1);
    check_error(wsrep::e_deadlock_error,
                wsrep::provider::error_certification_failed);
    cc.after_command_before_result();
    // Not cleared before the result is delivered
    check_error(wsrep::e_deadlock_error,
                wsrep::provider::error_certification_failed);
    cc.after_command_after_result();
    check_error(wsrep::e_success);
}

// With keep_command_error the error and status survive the end of the
// command and are cleared at the end of the next one.
BOOST_FIXTURE_TEST_CASE(client_state_error_kept_after_command,
                        client_state_error_fixture)
{
    end_command();
    BOOST_REQUIRE(cc.before_command(true) == 0);
    sc.provider().certify_result_ = wsrep::provider::error_certification_failed;
    BOOST_REQUIRE(cc.enter_toi_local(keys, buf) == 1);
    end_command();
    check_error(wsrep::e_deadlock_error,
                wsrep::provider::error_certification_failed);

    // keep_command_error is valid for one command only
    BOOST_REQUIRE(cc.before_command(false) == 0);
    check_error(wsrep::e_deadlock_error,
                wsrep::provider::error_certification_failed);
    end_command();
    check_error(wsrep::e_success);
}

// An error from a command which was not run with keep_command_error
// is not carried over to the next command.
BOOST_FIXTURE_TEST_CASE(client_state_error_not_kept_after_command,
                        client_state_error_fixture)
{
    BOOST_REQUIRE(cc.sync_wait(0) == 1);
    check_error(wsrep::e_not_supported_error);
    end_command();
    check_error(wsrep::e_success);
    BOOST_REQUIRE(cc.before_command() == 0);
    check_error(wsrep::e_success);
}

// BF abort while idle sets deadlock error on the next before_command()
// and does not record any provider status.
BOOST_FIXTURE_TEST_CASE(client_state_error_bf_abort_while_idle,
                        client_state_error_fixture)
{
    cc.start_transaction(wsrep::transaction_id(1));
    cc.after_statement();
    end_command();
    BOOST_REQUIRE(cc.state() == wsrep::client_state::s_idle);
    wsrep_test::bf_abort_unordered(cc);
    cc.sync_rollback_complete();
    BOOST_REQUIRE(tc.state() == wsrep::transaction::s_aborted);
    check_error(wsrep::e_success);

    BOOST_REQUIRE(cc.before_command() == 1);
    check_error(wsrep::e_deadlock_error);
    end_command();
    check_error(wsrep::e_success);
}
