#include <gtest/gtest.h>
#include <epix/pbr/scattering_medium.hpp>
#include <type_traits>

namespace {
using namespace epix::pbr;

TEST(MediumDefaults, PhaseUsesNativeAsymmetry) {
    const PhaseFunction phase{};
    EXPECT_EQ(phase.kind, PhaseFunction::Kind::Mie);
    EXPECT_FLOAT_EQ(phase.asymmetry, 0.8f);
}

TEST(MediumDefaults, PhaseSamplesMatchExplicitMie) {
    const PhaseFunction phase{};
    for (float angle : {-0.75f, 0.0f, 0.75f}) {
        EXPECT_FLOAT_EQ(phase.sample(angle), PhaseFunction::mie(0.8f).sample(angle));
    }
    EXPECT_GT(phase.sample(0.75f), phase.sample(-0.75f));
}

TEST(MediumDefaults, TermInheritsNativePhase) {
    const ScatteringTerm term{};
    EXPECT_EQ(term.phase.kind, PhaseFunction::Kind::Mie);
    EXPECT_FLOAT_EQ(term.phase.asymmetry, 0.8f);
}

TEST(MediumDefaults, ExplicitPhaseFactoryControl) {
    EXPECT_FLOAT_EQ(PhaseFunction::default_phase().asymmetry, 0.8f);
    EXPECT_EQ(PhaseFunction::isotropic().kind, PhaseFunction::Kind::Isotropic);
    EXPECT_EQ(PhaseFunction::rayleigh().kind, PhaseFunction::Kind::Rayleigh);
    EXPECT_FLOAT_EQ(PhaseFunction::mie(0.3f).asymmetry, 0.3f);
}

TEST(MediumDefaults, MediumUsesNativeResolutions) {
    const ScatteringMedium medium{};
    EXPECT_EQ(medium.falloff_resolution, 256u);
    EXPECT_EQ(medium.phase_resolution, 256u);
}

TEST(MediumDefaults, MediumContainsEarthlikeTerms) {
    const ScatteringMedium medium{};
    const auto explicit_medium = ScatteringMedium::earthlike(256, 256);
    ASSERT_EQ(medium.terms.size(), 3u);
    for (std::size_t i = 0; i < medium.terms.size(); ++i) {
        EXPECT_EQ(medium.terms[i].absorption, explicit_medium.terms[i].absorption);
        EXPECT_EQ(medium.terms[i].scattering, explicit_medium.terms[i].scattering);
        EXPECT_EQ(medium.terms[i].phase.kind, explicit_medium.terms[i].phase.kind);
        EXPECT_FLOAT_EQ(medium.terms[i].phase.asymmetry, explicit_medium.terms[i].phase.asymmetry);
    }
}

TEST(MediumDefaults, MediumUsesEarthlikeLabel) {
    EXPECT_EQ(ScatteringMedium{}.label, "earthlike_atmosphere");
}

TEST(MediumDefaults, MediumDensityLutEqualsExplicitEarthlike) {
    const auto actual = ScatteringMedium{}.density_lut();
    const auto expected = ScatteringMedium::earthlike(256, 256).density_lut();
    ASSERT_EQ(actual.size(), expected.size());
    EXPECT_EQ(actual, expected);
}

TEST(MediumDefaults, MediumScatteringLutEqualsExplicitEarthlike) {
    const auto actual = ScatteringMedium{}.scattering_lut();
    const auto expected = ScatteringMedium::earthlike(256, 256).scattering_lut();
    ASSERT_EQ(actual.size(), expected.size());
    EXPECT_EQ(actual, expected);
}

TEST(MediumDefaults, EarthlikeFactoryUsesNativeLabel) {
    EXPECT_EQ(ScatteringMedium::earthlike(8, 4).label, "earthlike_atmosphere");
}

TEST(MediumDefaults, ExplicitEmptyMakeControl) {
    const auto medium = ScatteringMedium::make(3, 5, {});
    EXPECT_EQ(medium.falloff_resolution, 3u);
    EXPECT_EQ(medium.phase_resolution, 5u);
    EXPECT_TRUE(medium.terms.empty());
    EXPECT_TRUE(medium.label.empty());
    EXPECT_EQ(medium.density_lut().size(), 6u);
    EXPECT_EQ(medium.scattering_lut().size(), 15u);
}

TEST(MediumDefaults, ExplicitEarthlikeLutControl) {
    const auto medium = ScatteringMedium::earthlike(8, 4);
    EXPECT_EQ(medium.terms.size(), 3u);
    EXPECT_EQ(medium.density_lut().size(), 16u);
    EXPECT_EQ(medium.scattering_lut().size(), 32u);
    EXPECT_GT(medium.density_lut()[12].x, 0.0f);
}

TEST(MediumDefaults, DensityBuilderControl) {
    const auto original = ScatteringMedium::earthlike(8, 4).with_label("custom");
    const auto scaled = original.with_density_multiplier(2.0f);
    EXPECT_EQ(scaled.label, original.label);
    ASSERT_EQ(scaled.terms.size(), original.terms.size());
    for (std::size_t i = 0; i < scaled.terms.size(); ++i) {
        EXPECT_EQ(scaled.terms[i].absorption, original.terms[i].absorption * 2.0f);
        EXPECT_EQ(scaled.terms[i].scattering, original.terms[i].scattering * 2.0f);
    }
}

TEST(MediumDefaults, DefaultTermDensitiesRemainZero) {
    const ScatteringTerm term{};
    EXPECT_EQ(term.absorption, glm::vec3(0.0f));
    EXPECT_EQ(term.scattering, glm::vec3(0.0f));
    EXPECT_EQ(term.falloff.kind, Falloff::Kind::Linear);
}

static_assert(std::is_aggregate_v<ScatteringMedium>);

TEST(MediumDefaults, ExplicitCustomMakeDoesNotInheritEarthlikeTerms) {
    ScatteringTerm term{.absorption = glm::vec3(2.0f),
                        .scattering = glm::vec3(3.0f),
                        .falloff = Falloff::linear(),
                        .phase = PhaseFunction::isotropic()};
    const auto medium = ScatteringMedium::make(3, 5, {term});
    EXPECT_TRUE(medium.label.empty());
    ASSERT_EQ(medium.terms.size(), 1u);
    EXPECT_EQ(medium.terms[0].absorption, term.absorption);
    EXPECT_EQ(medium.terms[0].scattering, term.scattering);
    EXPECT_EQ(medium.terms[0].phase.kind, PhaseFunction::Kind::Isotropic);
    EXPECT_EQ(medium.density_lut()[0], glm::vec4(glm::vec3(1.0f / 3.0f), 0.0f));
}

TEST(MediumDefaults, EmptyZeroResolutionMakeRemainsEmpty) {
    const auto medium = ScatteringMedium::make(0, 0, {});
    EXPECT_TRUE(medium.label.empty());
    EXPECT_TRUE(medium.terms.empty());
    EXPECT_TRUE(medium.density_lut().empty());
    EXPECT_TRUE(medium.scattering_lut().empty());
}

TEST(MediumDefaults, AggregateConstructionKeepsExplicitFields) {
    const ScatteringMedium medium{.label = "explicit", .falloff_resolution = 3,
                                  .phase_resolution = 5, .terms = {}};
    EXPECT_EQ(medium.label, "explicit");
    EXPECT_EQ(medium.falloff_resolution, 3u);
    EXPECT_EQ(medium.phase_resolution, 5u);
    EXPECT_TRUE(medium.terms.empty());
}
}  // namespace
