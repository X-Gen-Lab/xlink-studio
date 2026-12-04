#pragma once
#include "studio/runtime/session.hpp"
int run_session_cli(const studio::Deployment&, std::vector<studio::PortConfig>);
int run_publication(const studio::Deployment&, studio::PortConfig, studio::SamplePublication);
