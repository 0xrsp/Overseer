#pragma once
// OpenAI Responses adapter, ChatGPT plan variant (Sign in with ChatGPT): the same request / stream code as the API
// adapter on the public endpoint (POST https://api.openai.com/v1/responses with the OAuth access token as bearer),
// adjusted to the documented plan-usage rules (store:false + stream:true as always, no max_output_tokens, function
// tools in a namespace), the plan's model list format ({models:[{slug, display_name, visibility}]}) and its error
// bodies ({"detail":...}, subscription_sharing_* codes). Not registered globally: account_auth hands it out for
// ACCT_CHATGPT accounts.
#include "llm/provider.h"

const ProviderAdapter* openai_chatgpt_adapter();
