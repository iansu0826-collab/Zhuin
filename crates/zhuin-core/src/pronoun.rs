//! 他 or 她, from who is mentioned before the pronoun.
//!
//! Both sound the same, and neither language model can tell them apart across clauses: after
//! 我女朋友最近心情不好 and after 我男朋友最近心情不好 the neural model gives 她 nearly the same
//! score. The text before the pronoun often says it outright (我媽, 女同學, an earlier 她), so this
//! looks for such words and answers only when they all agree.

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Who {
    Female,
    Male,
    /// A person of unknown gender, or several people: the pronoun may mean them.
    Unknown,
    /// Looks like a person but is not one (母親節).
    Nobody,
}

const FEMALE: &str = "媽媽 我媽 你媽 妳媽 他媽 她媽 老媽 阿母 母親 婆婆 岳母 丈母娘 奶奶 阿嬤 阿媽 外婆 祖母 外祖母 姥姥 \
    姊姊 姐姐 我姊 我姐 你姊 你姐 他姊 他姐 她姊 她姐 大姊 大姐 二姊 二姐 老姊 老姐 阿姊 阿姐 表姊 表姐 堂姊 堂姐 \
    妹妹 我妹 你妹 他妹 她妹 小妹 老妹 表妹 堂妹 女兒 媳婦 孫女 姪女 外甥女 老婆 太太 妻子 女友 前妻 未婚妻 新娘 \
    阿姨 姑姑 姑媽 姨媽 舅媽 嬸嬸 伯母 嫂嫂 嫂子 大嫂 弟媳 小姐 女士 女生 女孩 女孩子 女人 女子 女性 女的 少女 美女 婦人 \
    老闆娘 學姊 學姐 學妹 空姐 女神 女王 公主 皇后 女星 女優 女主角 班花";
const MALE: &str = "爸爸 我爸 你爸 妳爸 他爸 她爸 老爸 阿爸 父親 公公 岳父 爺爺 阿公 外公 祖父 外祖父 姥爺 \
    哥哥 我哥 你哥 他哥 她哥 大哥 二哥 老哥 阿哥 表哥 堂哥 弟弟 我弟 你弟 他弟 她弟 小弟 老弟 表弟 堂弟 \
    兒子 女婿 孫子 姪子 外甥 老公 先生 丈夫 男友 前夫 未婚夫 新郎 \
    叔叔 伯伯 舅舅 姑丈 姨丈 姊夫 姐夫 妹夫 男士 男生 男孩 男孩子 男人 男子 男性 男的 帥哥 學長 學弟 男神 國王 王子 男星 男優 男主角";
/// After 女 or 男 these name a woman or a man.
const ANYONE: &str = "朋友 同學 同事 老師 導師 教授 醫生 醫師 護士 護理師 老闆 主管 經理 上司 主任 校長 院長 總統 市長 立委 部長 \
    客服 店員 司機 警察 律師 法官 記者 房東 房客 室友 鄰居 客人 客戶 顧客 病人 患者 學生 孩子 小孩 嬰兒 寶寶 \
    演員 歌手 明星 導演 作家 作者 設計師 工程師 教練 隊友 選手 球員 網友 助理 秘書 員工 外送員 業務 乘客 嫌犯 被告";
const SEVERAL: &str = "爸媽 父母 爸爸媽媽 夫妻 夫婦 情侶 男女 子女 兒女 姊妹 姐妹 兄弟 姊弟 姐弟 兄妹 他們 她們";
const NOBODY: &str = "母親節 父親節 媽祖 老婆餅 太太餅 公主病 其他 他人 吉他 他媽的 你媽的 妳媽的 先生娘 女生宿舍 男生宿舍 女性主義";

/// The name of a person (or a pronoun) at the start of `s`, the longest: its length and who.
fn person(s: &[char]) -> Option<(usize, Who)> {
    let longest = |list: &str, s: &[char]| {
        list.split_whitespace()
            .map(|w| (w, w.chars().count()))
            .filter(|&(w, n)| n <= s.len() && w.chars().eq(s[..n].iter().copied()))
            .map(|(_, n)| n)
            .max()
    };
    let mut best: Option<(usize, Who)> = None;
    let mut take = |n: Option<usize>, who| {
        if let Some(n) = n.filter(|&n| best.is_none_or(|b| n > b.0)) {
            best = Some((n, who));
        }
    };
    take(longest(NOBODY, s), Who::Nobody);
    take(longest(SEVERAL, s), Who::Unknown);
    take(longest(FEMALE, s), Who::Female);
    take(longest(MALE, s), Who::Male);
    take(longest(ANYONE, s), Who::Unknown);
    match s.first() {
        Some('女') => take(longest(ANYONE, &s[1..]).map(|n| n + 1), Who::Female),
        Some('男') => take(longest(ANYONE, &s[1..]).map(|n| n + 1), Who::Male),
        Some('她') => take(Some(1), Who::Female),
        Some('他') => take(Some(1), Who::Male),
        _ => {}
    }
    best
}

/// Whether 他 in this word of at most two characters is a person, so that 她 can stand there too
/// even if the dictionary lacks it (他說, 幫他; not 其他, 吉他, 他人).
pub fn replaceable(word: &str) -> bool {
    let s: Vec<char> = word.chars().collect();
    match s[..] {
        [_] => true,
        ['他' | '她', b] => !"人日鄉國處殺方律年山化".contains(b),
        [a, '他' | '她'] => !"其吉利排無".contains(a),
        _ => false,
    }
}

/// 她 or 他 for a pronoun typed right after `before`, when everybody mentioned there since the
/// last pronoun is of that gender; `None` when nobody is, or it is not clear who is meant. Someone
/// who only tells whose relative the next person is (我女朋友的爸爸) does not count, and somebody
/// mentioned in the pronoun's own clause is usually not who it means (女主角留在他身邊): they can
/// make it unclear, but not decide.
pub fn pronoun_after(before: &str) -> Option<char> {
    let s: Vec<char> = before.chars().collect();
    let clause = s.iter().rposition(|c| !c.is_alphanumeric()).map_or(0, |i| i + 1);
    let mut seen: Vec<Who> = Vec::new();
    let mut decided = false;
    let mut i = 0;
    while i < s.len() {
        let Some((n, who)) = person(&s[i..]) else {
            i += 1;
            continue;
        };
        let next = i + n;
        let owner = s.get(next) == Some(&'的') && person(&s[next + 1..]).is_some_and(|p| p.1 != Who::Nobody);
        if who != Who::Nobody && !owner {
            if n == 1 {
                seen.clear(); // a pronoun: who was meant so far is settled
            }
            decided |= n == 1 || i < clause;
            seen.push(who);
        }
        i = next;
    }
    let first = *seen.first()?;
    match first {
        _ if !decided || seen.iter().any(|&w| w != first) => None,
        Who::Female => Some('她'),
        Who::Male => Some('他'),
        _ => None,
    }
}

#[cfg(test)]
mod tests {
    use super::{pronoun_after, replaceable};

    #[test]
    fn only_pronouns_are_replaceable() {
        assert!(["他", "他說", "幫他", "她說"].iter().all(|w| replaceable(w)));
        assert!(["其他", "吉他", "他人", "維他命", ""].iter().all(|w| !replaceable(w)));
    }

    #[test]
    fn who_is_mentioned_decides() {
        for (before, want) in [
            ("我媽昨天生日，我買了蛋糕給", Some('她')),
            ("我爸昨天生日，我買了蛋糕給", Some('他')),
            ("新來的女老師很溫柔，", Some('她')),
            ("那位男演員演技很好，", Some('他')),
            // the owner does not count
            ("我女朋友的爸爸很嚴肅，", Some('他')),
            ("我爸的姊姊住台中，", Some('她')),
            // an earlier pronoun settles it, so one correction carries on
            ("我媽跟我爸吵架，她", Some('她')),
            ("她說", Some('她')),
            // unclear: both genders, someone unknown, several people, nobody
            ("我媽跟我爸吵架，", None),
            ("我太太去看醫生，", None),
            ("我姐姐結婚了，她們", None),
            ("老師今天請假，聽說", None),
            ("今天天氣很好，", None),
            ("", None),
            // mentioned in the same clause: does not decide, but can make it unclear
            ("渴望女主角留在", None),
            ("我媽很忙，我爸打電話給", None),
            ("我媽很忙，女兒打電話給", Some('她')),
            // not people
            ("母親節快到了，", None),
            ("我在學吉他，", None),
            ("其他", None),
        ] {
            assert_eq!(pronoun_after(before), want, "{before}");
        }
    }
}
