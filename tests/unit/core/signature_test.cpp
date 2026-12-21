#include <gtest/gtest.h>

#include "core/signature.h"

namespace rookie::nle {
namespace {

TEST(ContentSignatureTest, SameContentProducesSameSignature) {
    ContentHasher a;
    a.add_string("blur");
    a.add_i64(3);
    a.add_float(0.5F);

    ContentHasher b;
    b.add_string("blur");
    b.add_i64(3);
    b.add_float(0.5F);

    EXPECT_EQ(a.finish(), b.finish());
    EXPECT_FALSE(a.finish().is_nil());
}

TEST(ContentSignatureTest, DifferentContentChangesSignature) {
    ContentHasher a;
    a.add_string("blur");
    a.add_i64(3);

    ContentHasher b;
    b.add_string("blur");
    b.add_i64(4);

    EXPECT_NE(a.finish(), b.finish());
}

TEST(ContentSignatureTest, CombinesSignaturesDeterministically) {
    const ContentSignature lhs = hash_string("left");
    const ContentSignature rhs = hash_string("right");
    EXPECT_EQ(combine_signatures(lhs, rhs), combine_signatures(lhs, rhs));
    EXPECT_NE(combine_signatures(lhs, rhs), combine_signatures(rhs, lhs));
}

}  // namespace
}  // namespace rookie::nle
