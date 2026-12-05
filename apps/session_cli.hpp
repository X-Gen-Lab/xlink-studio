#pragma once
#include "studio/runtime/session.hpp"
int run_session_cli(const studio::Deployment&, std::vector<studio::PortConfig>,
                    std::optional<studio::TransactionActivation>,
                    std::optional<studio::NetworkActivation>);
int run_publication(const studio::Deployment&, studio::PortConfig, studio::SamplePublication);
