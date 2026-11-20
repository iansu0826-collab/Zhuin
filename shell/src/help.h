#pragma once
#include <string>
#include <vector>

// The help shown in the settings program: topics grouped in categories, and a forgiving search.
struct HelpTopic {
  const wchar_t* category;
  const wchar_t* title;
  const wchar_t* keywords;  // synonyms, English words and symbols people may search with (not shown)
  const wchar_t* body;      // the explanation ("\n" starts a new paragraph)
};

const std::vector<HelpTopic>& HelpTopics();
std::vector<std::wstring> HelpCategories();  // in display order

// Topics that match `query`, best first (indices into HelpTopics()). Matches whole phrases,
// partial characters ("刪詞" finds 自訂詞彙), shared two-character pieces, and English words
// with a typo ("grek" finds Greek letters). Several words separated by spaces all count.
std::vector<int> SearchHelp(const std::wstring& query);
