#pragma once
#include "studio/runtime/session.hpp"
int run_session_cli(const studio::Deployment&, std::vector<studio::PortConfig>,
                    std::optional<studio::TransactionActivation>);
int run_publication(const studio::Deployment&, studio::PortConfig, studio::SamplePublication);
