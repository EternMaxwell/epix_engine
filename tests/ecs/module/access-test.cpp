#include <gtest/gtest.h>
#ifndef EPIX_IMPORT_STD
#include <cstddef>
#include <utility>
#endif
#ifdef EPIX_IMPORT_STD
import std;
#endif
import epix.ecs;

TEST(ecs, access) {
    using namespace epix::ecs;
    // IDs (constructed directly from integers)
    TypeId A((size_t)1);
    TypeId B((size_t)2);
    TypeId C((size_t)3);
    TypeId D((size_t)64);
    TypeId E((size_t)130);

    // --- Basic add/remove and queries ---
    {
        Access acc;
        acc.add_component_read(A);
        EXPECT_TRUE(acc.has_component_read(A) && "A should be readable");
        EXPECT_TRUE(!acc.has_component_write(A) && "A should not be writable yet");

        acc.add_component_write(A);
        EXPECT_TRUE(acc.has_component_write(A) && "A should be writable after add_component_write");
        // writes are reads as well
        EXPECT_TRUE(acc.has_component_read(A) && "write implies read");

        acc.remove_component_write(A);
        EXPECT_TRUE(!acc.has_component_write(A) && "remove_component_write should clear write flag");

        acc.add_archetypal(B);
        EXPECT_TRUE(acc.has_archetypal(B) && "archetypal should be tracked");

        acc.remove_component_read(A);
        EXPECT_TRUE(!acc.has_component_read(A) && "remove_component_read should clear read");
    }

    // --- Range and inverted helpers ---
    {
        Access a;
        a.read_all_components();
        EXPECT_TRUE(a.is_read_all_components() && "read_all_components sets inverted read-all");
        a.write_all_components();
        EXPECT_TRUE(a.is_write_all_components() && "write_all_components sets inverted write-all");

        a.clear_writes();
        EXPECT_TRUE(!a.is_write_all_components() && "clear_writes should unset write_all_components");

        a.read_all_resources();
        EXPECT_TRUE(a.is_read_all_resources() && "read_all_resources");
        a.write_all_resources();
        EXPECT_TRUE(a.is_write_all_resources() && "write_all_resources");
    }

    // --- Merge behavior (non-inverted union semantics) ---
    {
        Access x;
        x.add_component_read(A);
        x.add_component_write(B);

        Access y;
        y.add_component_read(B);
        y.add_component_write(C);

        x.merge(y);
        // reads from both
        EXPECT_TRUE(x.has_component_read(A) && "merge keeps A read");
        EXPECT_TRUE(x.has_component_read(B) && "merge keeps B read");
        EXPECT_TRUE(x.has_component_read(C) && "merge adds C read via write->read");
        // writes union
        EXPECT_TRUE(x.has_component_write(B) && "merge keeps B write");
        EXPECT_TRUE(x.has_component_write(C) && "merge adds C write");
    }

    // --- Merge involving inverted flags (read_all + specific) ---
    {
        Access a;
        a.read_all_components();  // inverted reads

        Access b;
        b.add_component_read(A);
        b.add_component_write(D);

        // merging b into a should keep read-all semantics (inverted) but also set writes union
        a.merge(b);
        EXPECT_TRUE(a.is_read_all_components() && "inverted read-all preserved after merge");
        EXPECT_TRUE(a.has_component_write(D) && "writes from other are merged");
    }

    // --- Compatibility checks (components) ---
    {
        Access w;
        Access r;
        w.add_component_write(A);
        r.add_component_read(A);
        EXPECT_TRUE(!w.is_component_compatible(r) && "write/read conflict detected");

        r.clear();
        r.add_component_read(B);
        EXPECT_TRUE(w.is_component_compatible(r) && "different components should be compatible");

        Access w1;
        Access w2;
        w1.add_component_write(E);
        w2.add_component_write(E);
        EXPECT_TRUE(!w1.is_component_compatible(w2) && "write/write conflict on same high id");
    }

    // --- Compatibility checks (resources) ---
    {
        Access r1;
        Access r2;
        r1.add_resource_write(A);
        r2.add_resource_read(A);
        EXPECT_TRUE(!r1.is_resource_compatible(r2) && "resource write/read conflict");

        r2.clear();
        r2.add_resource_read(B);
        EXPECT_TRUE(r1.is_resource_compatible(r2) && "different resources should be compatible");
    }

    // --- AccessFilters and FilteredAccess behaviors ---
    {
        AccessFilters f1;
        f1.with.set(A.get());
        AccessFilters f2;
        f2.without.set(B.get());
        EXPECT_TRUE(!f1.ruled_out(f2) && "Not ruled out: does not exclude other's with");

        AccessFilters f3;
        f3.without.set(A.get());
        EXPECT_TRUE(f1.ruled_out(f3) && "Ruled out: f1 requires A, f3 forbids A");

        FilteredAccess fa1 = FilteredAccess::matches_everything();
        fa1.add_component_read(A);
        FilteredAccess fa2 = FilteredAccess::matches_everything();
        fa2.add_component_read(B);
        FilteredAccessSet fas;
        fas.add(std::move(fa1));
        fas.add(std::move(fa2));
        EXPECT_TRUE(fas.combined_access().has_any_read() && "combined_access from set should have reads");

        // append_or and merge_access
        FilteredAccess fa3;
        fa3.add_component_read(C);
        FilteredAccess fa4;
        fa4.add_component_write(C);
        fa3.append_or(fa4);
        // merge_access into a new one
        FilteredAccess m;
        m.merge_access(fa3);
        EXPECT_TRUE(m.access().has_any_read() || m.access().has_any_write());
    }

    // --- Resource read_all / write_all compatibility ---
    {
        Access read_all_res;
        read_all_res.read_all_resources();
        Access read_one;
        read_one.add_resource_read(A);
        Access write_one;
        write_one.add_resource_write(A);

        EXPECT_TRUE(read_all_res.is_resource_compatible(read_all_res));
        EXPECT_TRUE(read_all_res.is_resource_compatible(read_one));
        EXPECT_TRUE(read_one.is_resource_compatible(read_all_res));
        EXPECT_FALSE(read_all_res.is_resource_compatible(write_one));
        EXPECT_FALSE(write_one.is_resource_compatible(read_all_res));
    }

    // --- FilteredAccessSet external access isolation & operations ---
    {
        FilteredAccessSet empty;
        EXPECT_EQ(empty.external(1), nullptr);

        FilteredAccessSet local_all_write;
        local_all_write.write_all();

        FilteredAccessSet lhs;
        lhs.add_unfiltered_component_write(A);
        lhs.external_mut(5).add_unfiltered_component_write(A);
        lhs.external_mut(1).add_unfiltered_component_read(B);
        lhs.external_mut(3).add_unfiltered_component_write(C);
        EXPECT_NE(lhs.external(1), nullptr);
        EXPECT_NE(lhs.external(3), nullptr);
        EXPECT_NE(lhs.external(5), nullptr);
        EXPECT_EQ(lhs.external(0), nullptr);
        EXPECT_EQ(lhs.external(2), nullptr);
        EXPECT_EQ(lhs.external(6), nullptr);

        EXPECT_FALSE(lhs.is_compatible(local_all_write));
        FilteredAccess with_a = FilteredAccess::matches_everything();
        with_a.add_with(A);
        with_a.add_component_write(D);
        FilteredAccess without_a = FilteredAccess::matches_everything();
        without_a.add_without(A);
        without_a.add_component_read(D);
        FilteredAccessSet ruled_a;
        ruled_a.add(std::move(with_a));
        ruled_a.external_mut(3).add_unfiltered_component_write(C);
        FilteredAccessSet ruled_b;
        ruled_b.add(std::move(without_a));
        EXPECT_TRUE(ruled_a.is_compatible(ruled_b));
        ruled_b.external_mut(3).add_unfiltered_component_read(C);
        EXPECT_FALSE(ruled_a.is_compatible(ruled_b));
        EXPECT_TRUE(ruled_a.get_conflicts(ruled_b).ids.contains(C.get()));
        FilteredAccessSet only_ext;
        only_ext.external_mut(5).read_all();
        EXPECT_TRUE(local_all_write.is_compatible(only_ext));
        EXPECT_TRUE(local_all_write.get_conflicts(only_ext).empty());
        EXPECT_TRUE(only_ext.is_compatible(local_all_write));
        EXPECT_TRUE(only_ext.get_conflicts(local_all_write).empty());

        FilteredAccessSet rhs_disjoint;
        rhs_disjoint.external_mut(2).add_unfiltered_component_write(B);
        rhs_disjoint.external_mut(3).add_unfiltered_component_read(B);
        rhs_disjoint.external_mut(7).add_unfiltered_component_write(A);
        EXPECT_TRUE(lhs.is_compatible(rhs_disjoint));
        EXPECT_TRUE(lhs.get_conflicts(rhs_disjoint).empty());

        FilteredAccessSet rhs_conflict;
        rhs_conflict.external_mut(3).add_unfiltered_component_read(C);
        EXPECT_FALSE(lhs.is_compatible(rhs_conflict));
        const auto conflicts = lhs.get_conflicts(rhs_conflict);
        EXPECT_FALSE(conflicts.empty());
        EXPECT_TRUE(conflicts.ids.contains(C.get()));

        FilteredAccessSet copied = lhs;
        EXPECT_NE(copied.external(3), nullptr);
        EXPECT_FALSE(copied.is_compatible(rhs_conflict));

        FilteredAccessSet assigned;
        assigned = copied;
        EXPECT_NE(assigned.external(5), nullptr);

        FilteredAccessSet merged;
        merged.external_mut(3).add_unfiltered_component_read(B);
        merged.extend(std::move(copied));
        ASSERT_NE(merged.external(3), nullptr);
        EXPECT_TRUE(merged.external(3)->combined_access().has_component_read(B));
        EXPECT_TRUE(merged.external(3)->combined_access().has_component_write(C));

        merged.clear();
        EXPECT_EQ(merged.external(1), nullptr);
        EXPECT_EQ(merged.external(3), nullptr);
        EXPECT_TRUE(merged.is_compatible(rhs_conflict));
    }

    // --- Additional Access / AccessConflicts / FilteredAccess completeness ---
    {
        Access inv;
        inv.write_all_components();
        inv.remove_component_write(A);
        EXPECT_FALSE(inv.has_component_write(A));
        inv.add_component_write(A);
        EXPECT_TRUE(inv.has_component_write(A));
        inv.remove_component_read(B);
        EXPECT_FALSE(inv.has_component_read(B));
        inv.add_component_read(B);
        EXPECT_TRUE(inv.has_component_read(B));

        EXPECT_TRUE(inv.has_any_component_read());
        EXPECT_TRUE(inv.has_any_component_write());
        EXPECT_TRUE(inv.has_any_write());
        inv.read_all_resources();
        EXPECT_TRUE(inv.has_resource_read(A));
        EXPECT_FALSE(inv.has_resource_write(A));
        EXPECT_TRUE(inv.is_read_all());
        EXPECT_FALSE(inv.is_write_all());
        inv.add_component_write(B);
        inv.write_all_resources();
        EXPECT_TRUE(inv.has_resource_write(A));
        EXPECT_TRUE(inv.is_write_all());

        Access inv_lhs;
        inv_lhs.write_all_components();
        Access inv_rhs;
        inv_rhs.read_all_components();
        EXPECT_FALSE(inv_lhs.is_component_compatible(inv_rhs));
        const auto comp_all_conflict = inv_lhs.get_component_conflicts(inv_rhs);
        EXPECT_TRUE(comp_all_conflict.all);
        EXPECT_EQ(comp_all_conflict.to_string(), "[<all>]");

        inv_lhs.merge(inv_rhs);
        EXPECT_TRUE(inv_lhs.is_read_all_components());
        Access specific_write;
        specific_write.add_component_write(D);
        inv_lhs.merge(specific_write);

        Access inv_writes_other;
        inv_writes_other.write_all_components();
        inv_lhs.merge(inv_writes_other);

        Access res_w_all;
        res_w_all.write_all_resources();
        Access res_r_all;
        res_r_all.read_all_resources();
        const auto c1 = res_w_all.get_conflicts(res_r_all);
        const auto c2 = res_r_all.get_conflicts(res_w_all);
        EXPECT_TRUE(c1.all);
        EXPECT_TRUE(c2.all);

        Access res_spec_r;
        res_spec_r.add_resource_read(A);
        Access res_spec_w;
        res_spec_w.add_resource_write(B);
        const auto c3 = res_w_all.get_conflicts(res_spec_r);
        EXPECT_TRUE(c3.ids.contains(A.get()));
        EXPECT_FALSE(c3.to_string().empty());
        EXPECT_TRUE(res_spec_r.get_conflicts(res_w_all).ids.contains(A.get()));
        EXPECT_TRUE(res_r_all.get_conflicts(res_spec_w).ids.contains(B.get()));
        EXPECT_TRUE(res_spec_w.get_conflicts(res_r_all).ids.contains(B.get()));

        FilteredAccess nothing = FilteredAccess::matches_nothing();
        nothing.add_required(A);
        nothing.required_mut().set(B.get());
        nothing.add_resource_read(C);
        nothing.add_resource_write(D);
        EXPECT_TRUE(nothing.filters_mut().empty());
        EXPECT_FALSE(nothing.contains(C));
        FilteredAccess everything = FilteredAccess::matches_everything();
        everything.add_component_read(A);
        everything.add_without(B);
        EXPECT_TRUE(everything.contains(A));
        EXPECT_TRUE(everything.contains(B));
        EXPECT_FALSE(everything.contains(C));

        FilteredAccessSet fas_single;
        fas_single.add(everything);
        FilteredAccess write_a = FilteredAccess::matches_everything();
        write_a.add_component_write(A);
        const auto single_conflict = fas_single.get_conflicts(write_a);
        EXPECT_FALSE(single_conflict.empty());
        EXPECT_TRUE(single_conflict.ids.contains(A.get()));
    }

    // --- Entity/archetype structural access ---
    {
        Access ent_r;
        Access ent_w;
        EXPECT_FALSE(ent_r.has_entities_read());
        EXPECT_FALSE(ent_r.has_entities_write());
        ent_r.read_entities();
        EXPECT_TRUE(ent_r.has_entities_read());
        EXPECT_FALSE(ent_r.has_entities_write());
        EXPECT_TRUE(ent_r.has_any_read());
        EXPECT_FALSE(ent_r.has_any_write());
        ent_w.write_entities();
        EXPECT_TRUE(ent_w.has_entities_read());
        EXPECT_TRUE(ent_w.has_entities_write());
        EXPECT_TRUE(ent_w.has_any_read());
        EXPECT_TRUE(ent_w.has_any_write());
        EXPECT_TRUE(ent_r.is_entities_compatible(ent_r));
        EXPECT_TRUE(ent_r.is_compatible(ent_r));
        EXPECT_FALSE(ent_w.is_entities_compatible(ent_r));
        EXPECT_FALSE(ent_r.is_entities_compatible(ent_w));
        EXPECT_FALSE(ent_w.is_entities_compatible(ent_w));
        EXPECT_FALSE(ent_w.is_compatible(ent_r));
        EXPECT_TRUE(ent_w.get_conflicts(ent_r).all);
        EXPECT_TRUE(ent_r.get_conflicts(ent_w).all);

        Access empty_identity;
        EXPECT_TRUE(ent_w.is_entities_compatible(empty_identity));
        EXPECT_TRUE(empty_identity.is_entities_compatible(ent_w));

        Access comp_write_only;
        comp_write_only.add_component_write(A);
        comp_write_only.read_entities();
        EXPECT_TRUE(comp_write_only.is_compatible(ent_r));
        EXPECT_TRUE(ent_r.is_compatible(comp_write_only));

        Access merged_ent;
        merged_ent.merge(ent_w);
        EXPECT_TRUE(merged_ent.has_entities_read());
        EXPECT_TRUE(merged_ent.has_entities_write());
        merged_ent.clear_writes();
        EXPECT_TRUE(merged_ent.has_entities_read());
        EXPECT_FALSE(merged_ent.has_entities_write());
        merged_ent.clear();
        EXPECT_FALSE(merged_ent.has_entities_read());
        EXPECT_FALSE(merged_ent.has_entities_write());

        FilteredAccess fa_ent = FilteredAccess::matches_everything();
        fa_ent.access_mut().read_entities();
        FilteredAccess fa_w_all = FilteredAccess::matches_everything();
        fa_w_all.access_mut().write_all();
        FilteredAccess fa_r_all = FilteredAccess::matches_everything();
        fa_r_all.access_mut().read_all();
        EXPECT_FALSE(fa_w_all.is_compatible(fa_ent));
        EXPECT_TRUE(fa_r_all.is_compatible(fa_ent));
        FilteredAccessSet set_w_all;
        set_w_all.write_all();
        FilteredAccessSet set_ent;
        set_ent.add(fa_ent);
        EXPECT_FALSE(set_w_all.is_compatible(set_ent));
        EXPECT_TRUE(set_w_all.get_conflicts(set_ent).all);
        EXPECT_TRUE(set_w_all.get_conflicts(fa_ent).all);
        EXPECT_TRUE(set_ent.get_conflicts(fa_w_all).all);

    }
}
