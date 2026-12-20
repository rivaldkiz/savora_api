#include "TableauDeBordController.h"
#include "../utils/Outils.h"
#include <cmath>
#include <sstream>

using namespace drogon;
using namespace Outils;

static const std::vector<std::string> TOUS_LES_ROLES = {};

// Texte de la colonne, ou null JSON si la valeur est NULL en base
static Json::Value texteOuNull(const orm::Row &ligne, const char *colonne)
{
    if (ligne[colonne].isNull())
        return Json::Value();
    return Json::Value(ligne[colonne].as<std::string>());
}

// Colonne JSON lue comme un objet ; null si absente ou invalide
static Json::Value jsonDepuisTexte(const orm::Row &ligne, const char *colonne)
{
    if (ligne[colonne].isNull())
        return Json::Value();
    Json::CharReaderBuilder constructeur;
    std::string erreurs;
    std::istringstream flux(ligne[colonne].as<std::string>());
    Json::Value valeur;
    if (Json::parseFromStream(constructeur, flux, &valeur, &erreurs))
        return valeur;
    return Json::Value();
}

// ------------------------------------------------------------
// GET /api/v1/entreprises/{id}/tableau-de-bord
// Les étapes sont définies de la dernière à la première, puis lancées dans l'ordre.
// ------------------------------------------------------------
void TableauDeBordController::tableau(const HttpRequestPtr &req,
                                      std::function<void(const HttpResponsePtr &)> &&callback,
                                      uint64_t entrepriseId)
{
    avecMembre(req, entrepriseId, TOUS_LES_ROLES, callback, [=](const Membre &m)
               {
        auto db = app().getDbClient();
        auto erreurBd = [callback](const orm::DrogonDbException &e) { erreurServeur(callback, e); };
        auto corps = std::make_shared<Json::Value>();

        const std::string role = m.role;
        const uint64_t membreId = m.id;
        const bool admin = (role == "ADMIN_ENTREPRISE");
        const bool technicien = (role == "TECHNICIEN");
        (*corps)["role"] = role;

        auto envoyer = [=]() { callback(HttpResponse::newHttpJsonResponse(*corps)); };

        // 7) Activité récente : journal d'audit de l'entreprise (administrateur)
        auto etapeActivite = [=]() {
            if (!admin)
            {
                (*corps)["activite"] = Json::Value(Json::arrayValue);
                envoyer();
                return;
            }
            db->execSqlAsync(
                "SELECT a.action, a.entite, a.nouvelle_valeur, a.created_at, u.nom AS auteur "
                "FROM AUDIT_LOG a LEFT JOIN UTILISATEUR u ON u.id = a.utilisateur_id "
                "WHERE a.entreprise_id = ? ORDER BY a.created_at DESC, a.id DESC LIMIT 10",
                [=](const orm::Result &r) {
                    Json::Value liste(Json::arrayValue);
                    for (const auto &l : r)
                    {
                        Json::Value e;
                        e["action"] = l["action"].as<std::string>();
                        e["entite"] = texteOuNull(l, "entite");
                        e["created_at"] = l["created_at"].as<std::string>();
                        e["auteur"] = texteOuNull(l, "auteur");
                        e["details"] = jsonDepuisTexte(l, "nouvelle_valeur");
                        liste.append(e);
                    }
                    (*corps)["activite"] = liste;
                    envoyer();
                },
                erreurBd,
                entrepriseId);
        };

        // 6) Abonnement actuel (administrateur)
        auto etapeAbonnement = [=]() {
            if (!admin)
            {
                (*corps)["abonnement"] = Json::Value();
                etapeActivite();
                return;
            }
            db->execSqlAsync(
                "SELECT a.date_fin, DATEDIFF(a.date_fin, CURDATE()) AS jours_restants, "
                "       p.nom, p.prix, p.max_utilisateurs, "
                "       (SELECT COUNT(*) FROM MEMBRE_ENTREPRISE WHERE entreprise_id = ? AND statut = 'ACTIF') AS membres_actifs, "
                "       (SELECT COUNT(*) FROM ABONNEMENT x WHERE x.entreprise_id = ? AND x.statut = 'EN_ATTENTE') AS en_attente "
                "FROM ABONNEMENT a JOIN PLAN_ABONNEMENT p ON p.id = a.plan_id "
                "WHERE a.entreprise_id = ? AND a.statut = 'ACTIF' ORDER BY a.date_fin DESC LIMIT 1",
                [=](const orm::Result &r) {
                    if (r.empty())
                    {
                        (*corps)["abonnement"] = Json::Value();
                    }
                    else
                    {
                        const auto &l = r[0];
                        Json::Value a;
                        a["plan_nom"] = l["nom"].as<std::string>();
                        a["prix"] = l["prix"].as<double>();
                        a["date_fin"] = l["date_fin"].as<std::string>();
                        a["jours_restants"] = l["jours_restants"].as<int>();
                        a["max_utilisateurs"] = l["max_utilisateurs"].isNull()
                                                    ? Json::Value()
                                                    : Json::Value(l["max_utilisateurs"].as<int>());
                        a["membres_actifs"] = (Json::Int64)l["membres_actifs"].as<int64_t>();
                        a["en_attente"] = (Json::Int64)l["en_attente"].as<int64_t>();
                        (*corps)["abonnement"] = a;
                    }
                    etapeActivite();
                },
                erreurBd,
                entrepriseId, entrepriseId, entrepriseId);
        };

        // 5) Activité de l'équipe (administrateur et agent)
        auto etapeEquipe = [=]() {
            if (technicien)
            {
                (*corps)["equipe"] = Json::Value(Json::arrayValue);
                etapeAbonnement();
                return;
            }
            db->execSqlAsync(
                "SELECT m.id, m.role, u.nom, "
                " (SELECT COUNT(*) FROM TICKET t WHERE t.membre_assigne_id = m.id "
                "   AND t.statut IN ('EN_COURS', 'EN_ATTENTE_CLIENT')) AS en_cours, "
                " (SELECT COUNT(*) FROM TICKET t WHERE t.membre_assigne_id = m.id "
                "   AND t.statut IN ('RESOLU', 'CLOTURE') AND t.date_resolution >= DATE_SUB(NOW(), INTERVAL 30 DAY)) AS resolus_30j, "
                " (SELECT COUNT(*) FROM INTERVENTION i WHERE i.technicien_id = m.id "
                "   AND i.statut IN ('PLANIFIEE', 'EN_COURS')) AS interventions_a_venir, "
                " (SELECT COUNT(*) FROM INTERVENTION i WHERE i.technicien_id = m.id "
                "   AND i.statut = 'TERMINEE' AND i.date_fin >= DATE_SUB(NOW(), INTERVAL 30 DAY)) AS interventions_terminees "
                "FROM MEMBRE_ENTREPRISE m JOIN UTILISATEUR u ON u.id = m.utilisateur_id "
                "WHERE m.entreprise_id = ? AND m.statut = 'ACTIF' "
                "ORDER BY FIELD(m.role, 'ADMIN_ENTREPRISE', 'AGENT_SAV', 'TECHNICIEN'), u.nom",
                [=](const orm::Result &r) {
                    Json::Value liste(Json::arrayValue);
                    for (const auto &l : r)
                    {
                        Json::Value e;
                        e["id"] = (Json::UInt64)l["id"].as<uint64_t>();
                        e["nom"] = l["nom"].as<std::string>();
                        e["role"] = l["role"].as<std::string>();
                        e["en_cours"] = (Json::Int64)l["en_cours"].as<int64_t>();
                        e["resolus_30j"] = (Json::Int64)l["resolus_30j"].as<int64_t>();
                        e["interventions_a_venir"] = (Json::Int64)l["interventions_a_venir"].as<int64_t>();
                        e["interventions_terminees"] = (Json::Int64)l["interventions_terminees"].as<int64_t>();
                        liste.append(e);
                    }
                    (*corps)["equipe"] = liste;
                    etapeAbonnement();
                },
                erreurBd,
                entrepriseId);
        };

        // 4) Interventions des 7 prochains jours (et celles restées planifiées après leur date)
        auto etapeInterventions = [=]() {
            db->execSqlAsync(
                "SELECT i.id, i.type, i.statut, i.date_debut, "
                "       (i.statut = 'PLANIFIEE' AND i.date_debut < NOW()) AS en_retard, "
                "       t.reference, t.titre, c.nom AS client_nom, ut.nom AS technicien_nom "
                "FROM INTERVENTION i "
                "JOIN TICKET t ON t.id = i.ticket_id "
                "JOIN MEMBRE_ENTREPRISE mt ON mt.id = i.technicien_id "
                "JOIN UTILISATEUR ut ON ut.id = mt.utilisateur_id "
                "JOIN UTILISATEUR c ON c.id = t.utilisateur_id "
                "WHERE t.entreprise_id = ? AND i.statut IN ('PLANIFIEE', 'EN_COURS') AND i.date_debut IS NOT NULL "
                "AND i.date_debut < DATE_ADD(CURDATE(), INTERVAL 8 DAY) "
                "AND (? <> 'TECHNICIEN' OR i.technicien_id = ?) "
                "ORDER BY i.date_debut LIMIT 8",
                [=](const orm::Result &r) {
                    Json::Value liste(Json::arrayValue);
                    for (const auto &l : r)
                    {
                        Json::Value e;
                        e["id"] = (Json::UInt64)l["id"].as<uint64_t>();
                        e["type"] = l["type"].as<std::string>();
                        e["statut"] = l["statut"].as<std::string>();
                        e["date_debut"] = l["date_debut"].as<std::string>();
                        e["en_retard"] = l["en_retard"].as<int>() != 0;
                        e["reference"] = l["reference"].as<std::string>();
                        e["titre"] = l["titre"].as<std::string>();
                        e["client_nom"] = l["client_nom"].as<std::string>();
                        e["technicien_nom"] = l["technicien_nom"].as<std::string>();
                        liste.append(e);
                    }
                    (*corps)["interventions"] = liste;
                    etapeEquipe();
                },
                erreurBd,
                entrepriseId, role, membreId);
        };

        // 3) Liste prioritaire de tickets : à traiter (équipe) ou en cours (technicien)
        auto etapeTickets = [=]() {
            const std::string debutSql =
                "SELECT t.id, t.reference, t.titre, t.priorite, t.statut, t.created_at, "
                "       c.nom AS client_nom, al.nom_produit AS bien_nom "
                "FROM TICKET t JOIN UTILISATEUR c ON c.id = t.utilisateur_id "
                "LEFT JOIN BIEN_CLIENT b ON b.id = t.bien_client_id "
                "LEFT JOIN ACQUISITION_LIGNE al ON al.id = b.acquisition_ligne_id ";
            const std::string finSql =
                "ORDER BY FIELD(t.priorite, 'URGENTE', 'HAUTE', 'NORMALE', 'BASSE'), t.created_at LIMIT 6";

            auto apresTickets = [=](const orm::Result &r) {
                Json::Value liste(Json::arrayValue);
                for (const auto &l : r)
                {
                    Json::Value e;
                    e["id"] = (Json::UInt64)l["id"].as<uint64_t>();
                    e["reference"] = l["reference"].as<std::string>();
                    e["titre"] = l["titre"].as<std::string>();
                    e["priorite"] = l["priorite"].as<std::string>();
                    e["statut"] = l["statut"].as<std::string>();
                    e["created_at"] = l["created_at"].as<std::string>();
                    e["client_nom"] = l["client_nom"].as<std::string>();
                    e["bien_nom"] = texteOuNull(l, "bien_nom");
                    liste.append(e);
                }
                (*corps)["tickets"] = liste;
                etapeInterventions();
            };

            if (technicien)
                db->execSqlAsync(
                    debutSql +
                        "WHERE t.entreprise_id = ? AND t.statut IN ('EN_COURS', 'EN_ATTENTE_CLIENT') "
                        "AND (t.membre_assigne_id = ? OR EXISTS (SELECT 1 FROM INTERVENTION i "
                        "     WHERE i.ticket_id = t.id AND i.technicien_id = ?)) " +
                        finSql,
                    apresTickets, erreurBd, entrepriseId, membreId, membreId);
            else
                db->execSqlAsync(debutSql + "WHERE t.entreprise_id = ? AND t.statut = 'OUVERT' " + finSql,
                                 apresTickets, erreurBd, entrepriseId);
        };

        // 2) Compteurs d'interventions
        auto etapeCompteursInterventions = [=]() {
            db->execSqlAsync(
                "SELECT COALESCE(SUM(i.statut IN ('PLANIFIEE', 'EN_COURS')), 0) AS a_venir, "
                "       COALESCE(SUM(i.statut = 'PLANIFIEE' AND i.date_debut < NOW()), 0) AS en_retard, "
                "       COALESCE(SUM(i.statut = 'TERMINEE' AND i.date_fin >= DATE_SUB(NOW(), INTERVAL 30 DAY)), 0) AS terminees_30j "
                "FROM INTERVENTION i JOIN TICKET t ON t.id = i.ticket_id "
                "WHERE t.entreprise_id = ? AND (? <> 'TECHNICIEN' OR i.technicien_id = ?)",
                [=](const orm::Result &r) {
                    auto &ind = (*corps)["indicateurs"];
                    ind["interventions_a_venir"] = (Json::Int64)r[0]["a_venir"].as<int64_t>();
                    ind["interventions_en_retard"] = (Json::Int64)r[0]["en_retard"].as<int64_t>();
                    ind["interventions_terminees_30j"] = (Json::Int64)r[0]["terminees_30j"].as<int64_t>();
                    etapeTickets();
                },
                erreurBd,
                entrepriseId, role, membreId);
        };

        // 1) Compteurs de tickets (un technicien ne compte que les siens)
        db->execSqlAsync(
            "SELECT COALESCE(SUM(t.statut = 'OUVERT'), 0) AS a_traiter, "
            "       COALESCE(SUM(t.statut IN ('EN_COURS', 'EN_ATTENTE_CLIENT')), 0) AS en_cours, "
            "       COALESCE(SUM(t.statut IN ('RESOLU', 'CLOTURE') AND t.date_resolution >= DATE_SUB(NOW(), INTERVAL 30 DAY)), 0) AS resolus_30j, "
            "       COALESCE(SUM(t.created_at >= DATE_SUB(NOW(), INTERVAL 30 DAY)), 0) AS crees_30j, "
            "       COALESCE(SUM(t.statut = 'OUVERT' AND t.created_at < DATE_SUB(NOW(), INTERVAL 48 HOUR)), 0) AS anciens_ouverts, "
            "       AVG(CASE WHEN t.date_resolution >= DATE_SUB(NOW(), INTERVAL 30 DAY) "
            "                THEN TIMESTAMPDIFF(MINUTE, t.created_at, t.date_resolution) END) AS delai_minutes "
            "FROM TICKET t "
            "WHERE t.entreprise_id = ? AND (? <> 'TECHNICIEN' OR t.membre_assigne_id = ? "
            "      OR EXISTS (SELECT 1 FROM INTERVENTION i WHERE i.ticket_id = t.id AND i.technicien_id = ?))",
            [=](const orm::Result &r) {
                const auto &l = r[0];
                auto &ind = (*corps)["indicateurs"];
                ind["a_traiter"] = (Json::Int64)l["a_traiter"].as<int64_t>();
                ind["en_cours"] = (Json::Int64)l["en_cours"].as<int64_t>();
                ind["resolus_30j"] = (Json::Int64)l["resolus_30j"].as<int64_t>();
                ind["crees_30j"] = (Json::Int64)l["crees_30j"].as<int64_t>();
                ind["anciens_ouverts"] = (Json::Int64)l["anciens_ouverts"].as<int64_t>();
                if (l["delai_minutes"].isNull())
                    ind["delai_moyen_heures"] = Json::Value();
                else
                    ind["delai_moyen_heures"] = std::round(l["delai_minutes"].as<double>() / 6.0) / 10.0;
                etapeCompteursInterventions();
            },
            erreurBd,
            entrepriseId, role, membreId, membreId); });
}

// ============================================================
// Tableaux de bord dédiés : agent SAV et technicien
// ============================================================

static const std::vector<std::string> ROLES_SAV = {"ADMIN_ENTREPRISE", "AGENT_SAV"};
static const std::vector<std::string> ROLE_TECHNICIEN = {"TECHNICIEN"};

// Début commun des requêtes de tickets (client et produit inclus)
static const std::string SQL_TICKETS =
    "SELECT t.id, t.reference, t.titre, t.priorite, t.statut, t.created_at, t.updated_at, "
    "       c.nom AS client_nom, al.nom_produit AS bien_nom "
    "FROM TICKET t JOIN UTILISATEUR c ON c.id = t.utilisateur_id "
    "LEFT JOIN BIEN_CLIENT b ON b.id = t.bien_client_id "
    "LEFT JOIN ACQUISITION_LIGNE al ON al.id = b.acquisition_ligne_id ";

static const std::string ORDRE_PRIORITE =
    "ORDER BY FIELD(t.priorite, 'URGENTE', 'HAUTE', 'NORMALE', 'BASSE'), t.created_at ";

static const std::string SQL_INTERVENTIONS_SEMAINE =
    "SELECT i.id, i.type, i.statut, i.date_debut, "
    "       (i.statut = 'PLANIFIEE' AND i.date_debut < NOW()) AS en_retard, "
    "       t.reference, t.titre, c.nom AS client_nom, ut.nom AS technicien_nom "
    "FROM INTERVENTION i "
    "JOIN TICKET t ON t.id = i.ticket_id "
    "JOIN MEMBRE_ENTREPRISE mt ON mt.id = i.technicien_id "
    "JOIN UTILISATEUR ut ON ut.id = mt.utilisateur_id "
    "JOIN UTILISATEUR c ON c.id = t.utilisateur_id "
    "WHERE t.entreprise_id = ? AND i.statut IN ('PLANIFIEE', 'EN_COURS') AND i.date_debut IS NOT NULL "
    "AND i.date_debut < DATE_ADD(CURDATE(), INTERVAL 8 DAY) "
    "ORDER BY i.date_debut LIMIT 8";

static const std::string SQL_EQUIPE =
    "SELECT m.id, m.role, u.nom, u.photo, "
    " (SELECT COUNT(*) FROM TICKET t WHERE t.membre_assigne_id = m.id "
    "   AND t.statut IN ('EN_COURS', 'EN_ATTENTE_CLIENT')) AS en_cours, "
    " (SELECT COUNT(*) FROM TICKET t WHERE t.membre_assigne_id = m.id "
    "   AND t.statut IN ('RESOLU', 'CLOTURE') AND t.date_resolution >= DATE_SUB(NOW(), INTERVAL 30 DAY)) AS resolus_30j, "
    " (SELECT COUNT(*) FROM INTERVENTION i WHERE i.technicien_id = m.id "
    "   AND i.statut IN ('PLANIFIEE', 'EN_COURS')) AS interventions_a_venir, "
    " (SELECT COUNT(*) FROM INTERVENTION i WHERE i.technicien_id = m.id "
    "   AND i.statut = 'TERMINEE' AND i.date_fin >= DATE_SUB(NOW(), INTERVAL 30 DAY)) AS interventions_terminees "
    "FROM MEMBRE_ENTREPRISE m JOIN UTILISATEUR u ON u.id = m.utilisateur_id "
    "WHERE m.entreprise_id = ? AND m.statut = 'ACTIF' "
    "ORDER BY FIELD(m.role, 'ADMIN_ENTREPRISE', 'AGENT_SAV', 'TECHNICIEN'), u.nom";

static Json::Value ticketsEnJson(const orm::Result &r)
{
    Json::Value liste(Json::arrayValue);
    for (const auto &l : r)
    {
        Json::Value e;
        e["id"] = (Json::UInt64)l["id"].as<uint64_t>();
        e["reference"] = l["reference"].as<std::string>();
        e["titre"] = l["titre"].as<std::string>();
        e["priorite"] = l["priorite"].as<std::string>();
        e["statut"] = l["statut"].as<std::string>();
        e["created_at"] = l["created_at"].as<std::string>();
        e["updated_at"] = l["updated_at"].as<std::string>();
        e["client_nom"] = l["client_nom"].as<std::string>();
        e["bien_nom"] = texteOuNull(l, "bien_nom");
        liste.append(e);
    }
    return liste;
}

static Json::Value interventionsSemaineEnJson(const orm::Result &r)
{
    Json::Value liste(Json::arrayValue);
    for (const auto &l : r)
    {
        Json::Value e;
        e["id"] = (Json::UInt64)l["id"].as<uint64_t>();
        e["type"] = l["type"].as<std::string>();
        e["statut"] = l["statut"].as<std::string>();
        e["date_debut"] = l["date_debut"].as<std::string>();
        e["en_retard"] = l["en_retard"].as<int>() != 0;
        e["reference"] = l["reference"].as<std::string>();
        e["titre"] = l["titre"].as<std::string>();
        e["client_nom"] = l["client_nom"].as<std::string>();
        e["technicien_nom"] = l["technicien_nom"].as<std::string>();
        liste.append(e);
    }
    return liste;
}

static Json::Value equipeEnJson(const orm::Result &r)
{
    Json::Value liste(Json::arrayValue);
    for (const auto &l : r)
    {
        Json::Value e;
        e["id"] = (Json::UInt64)l["id"].as<uint64_t>();
        e["nom"] = l["nom"].as<std::string>();
        e["role"] = l["role"].as<std::string>();
        e["en_cours"] = (Json::Int64)l["en_cours"].as<int64_t>();
        e["photo"] = l["photo"].isNull() ? Json::Value() : Json::Value(l["photo"].as<std::string>());
        e["resolus_30j"] = (Json::Int64)l["resolus_30j"].as<int64_t>();
        e["interventions_a_venir"] = (Json::Int64)l["interventions_a_venir"].as<int64_t>();
        e["interventions_terminees"] = (Json::Int64)l["interventions_terminees"].as<int64_t>();
        liste.append(e);
    }
    return liste;
}

// ------------------------------------------------------------
// GET /api/v1/entreprises/{id}/tableau-de-bord/sav
// ------------------------------------------------------------
void TableauDeBordController::sav(const HttpRequestPtr &req,
                                  std::function<void(const HttpResponsePtr &)> &&callback,
                                  uint64_t entrepriseId)
{
    avecMembre(req, entrepriseId, ROLES_SAV, callback, [=](const Membre &m)
               {
        auto db = app().getDbClient();
        auto erreurBd = [callback](const orm::DrogonDbException &e) { erreurServeur(callback, e); };
        auto corps = std::make_shared<Json::Value>();
        const uint64_t membreId = m.id;

        auto envoyer = [=]() { callback(HttpResponse::newHttpJsonResponse(*corps)); };

        // 8) Charge de l'équipe
        auto etapeEquipe = [=]() {
            db->execSqlAsync(
                SQL_EQUIPE,
                [=](const orm::Result &r) {
                    (*corps)["equipe"] = equipeEnJson(r);
                    envoyer();
                },
                erreurBd, entrepriseId);
        };

        // 7) Interventions des 7 prochains jours
        auto etapeInterventions = [=]() {
            db->execSqlAsync(
                SQL_INTERVENTIONS_SEMAINE,
                [=](const orm::Result &r) {
                    (*corps)["interventions"] = interventionsSemaineEnJson(r);
                    etapeEquipe();
                },
                erreurBd, entrepriseId);
        };

        // 6) Tickets résolus qui attendent la confirmation du client (les plus anciens d'abord)
        auto etapeAConfirmer = [=]() {
            db->execSqlAsync(
                "SELECT t.id, t.reference, t.titre, t.priorite, t.statut, cu.nom AS client_nom, "
                "       DATEDIFF(CURDATE(), DATE(t.date_resolution)) AS jours "
                "FROM TICKET t JOIN UTILISATEUR cu ON cu.id = t.utilisateur_id "
                                "WHERE t.entreprise_id = ? AND t.statut IN ('OUVERT', 'EN_COURS', 'EN_ATTENTE_CLIENT', 'RESOLU') ",
                [=](const orm::Result &r) {
                    Json::Value liste(Json::arrayValue);
                    for (const auto &l : r)
                    {
                        Json::Value e;
                        e["id"] = (Json::UInt64)l["id"].as<uint64_t>();
                        e["reference"] = l["reference"].as<std::string>();
                        e["titre"] = l["titre"].as<std::string>();
                        e["priorite"] = l["priorite"].as<std::string>();
                        e["statut"] = l["statut"].as<std::string>();
                        e["client_nom"] = l["client_nom"].as<std::string>();
                        e["jours"] = l["jours"].isNull() ? 0 : l["jours"].as<int>();
                        liste.append(e);
                    }
                    (*corps)["a_confirmer"] = liste;
                    etapeInterventions();
                },
                erreurBd, entrepriseId);
        };

        // 5) Réponses de clients : le dernier message public du ticket vient du client
        auto etapeReponses = [=]() {
            db->execSqlAsync(
                "SELECT t.id, t.reference, t.titre, t.priorite, t.statut, cu.nom AS client_nom, "
                "       c.created_at AS dernier_message "
                "FROM TICKET t "
                "JOIN TICKET_COMMENTAIRE c ON c.id = (SELECT c2.id FROM TICKET_COMMENTAIRE c2 "
                "     WHERE c2.ticket_id = t.id AND c2.visibilite = 'PUBLIQUE' "
                "     ORDER BY c2.created_at DESC, c2.id DESC LIMIT 1) "
                "JOIN UTILISATEUR cu ON cu.id = t.utilisateur_id "
                "WHERE t.entreprise_id = ? AND t.statut IN ('OUVERT', 'EN_COURS', 'EN_ATTENTE_CLIENT') "
                "AND c.utilisateur_id = t.utilisateur_id "
                "ORDER BY c.created_at LIMIT 6",
                [=](const orm::Result &r) {
                    Json::Value liste(Json::arrayValue);
                    for (const auto &l : r)
                    {
                        Json::Value e;
                        e["id"] = (Json::UInt64)l["id"].as<uint64_t>();
                        e["reference"] = l["reference"].as<std::string>();
                        e["titre"] = l["titre"].as<std::string>();
                        e["priorite"] = l["priorite"].as<std::string>();
                        e["statut"] = l["statut"].as<std::string>();
                        e["client_nom"] = l["client_nom"].as<std::string>();
                        e["dernier_message"] = l["dernier_message"].as<std::string>();
                        liste.append(e);
                    }
                    (*corps)["reponses_clients"] = liste;
                    etapeAConfirmer();
                },
                erreurBd, entrepriseId);
        };

        // 4) Mes tickets en cours (affectés à l'agent connecté)
        auto etapeMesTickets = [=]() {
            db->execSqlAsync(
                SQL_TICKETS +
                    "WHERE t.entreprise_id = ? AND t.membre_assigne_id = ? "
                    "AND t.statut IN ('EN_COURS', 'EN_ATTENTE_CLIENT') " +
                    ORDRE_PRIORITE + "LIMIT 6",
                [=](const orm::Result &r) {
                    (*corps)["mes_tickets"] = ticketsEnJson(r);
                    etapeReponses();
                },
                erreurBd, entrepriseId, membreId);
        };

        // 3) File d'attente : tickets ouverts, du plus urgent au plus ancien
        auto etapeFile = [=]() {
            db->execSqlAsync(
                SQL_TICKETS + "WHERE t.entreprise_id = ? AND t.statut = 'OUVERT' " + ORDRE_PRIORITE + "LIMIT 8",
                [=](const orm::Result &r) {
                    (*corps)["file"] = ticketsEnJson(r);
                    etapeMesTickets();
                },
                erreurBd, entrepriseId);
        };

        // 2) Compteurs d'interventions
        auto etapeCompteursInterventions = [=]() {
            db->execSqlAsync(
                "SELECT COALESCE(SUM(i.statut IN ('PLANIFIEE', 'EN_COURS')), 0) AS a_venir, "
                "       COALESCE(SUM(i.statut = 'PLANIFIEE' AND i.date_debut < NOW()), 0) AS en_retard "
                "FROM INTERVENTION i JOIN TICKET t ON t.id = i.ticket_id WHERE t.entreprise_id = ?",
                [=](const orm::Result &r) {
                    auto &ind = (*corps)["indicateurs"];
                    ind["interventions_a_venir"] = (Json::Int64)r[0]["a_venir"].as<int64_t>();
                    ind["interventions_en_retard"] = (Json::Int64)r[0]["en_retard"].as<int64_t>();
                    etapeFile();
                },
                erreurBd, entrepriseId);
        };

        // 1) Compteurs de tickets
        db->execSqlAsync(
            "SELECT COALESCE(SUM(t.statut = 'OUVERT'), 0) AS a_traiter, "
            "       COALESCE(SUM(t.membre_assigne_id = ? AND t.statut IN ('EN_COURS', 'EN_ATTENTE_CLIENT')), 0) AS mes_tickets, "
            "       COALESCE(SUM(t.statut = 'EN_ATTENTE_CLIENT'), 0) AS en_attente_client, "
            "       COALESCE(SUM(t.statut = 'RESOLU'), 0) AS a_confirmer, "
            "       COALESCE(SUM(t.priorite IN ('URGENTE', 'HAUTE') AND t.statut IN ('OUVERT', 'EN_COURS', 'EN_ATTENTE_CLIENT')), 0) AS urgents, "
            "       COALESCE(SUM(t.statut = 'OUVERT' AND t.created_at < DATE_SUB(NOW(), INTERVAL 48 HOUR)), 0) AS anciens_ouverts "
            "FROM TICKET t WHERE t.entreprise_id = ?",
            [=](const orm::Result &r) {
                const auto &l = r[0];
                auto &ind = (*corps)["indicateurs"];
                ind["a_traiter"] = (Json::Int64)l["a_traiter"].as<int64_t>();
                ind["mes_tickets"] = (Json::Int64)l["mes_tickets"].as<int64_t>();
                ind["en_attente_client"] = (Json::Int64)l["en_attente_client"].as<int64_t>();
                ind["a_confirmer"] = (Json::Int64)l["a_confirmer"].as<int64_t>();
                ind["urgents"] = (Json::Int64)l["urgents"].as<int64_t>();
                ind["anciens_ouverts"] = (Json::Int64)l["anciens_ouverts"].as<int64_t>();
                etapeCompteursInterventions();
            },
            erreurBd, membreId, entrepriseId); });
}

// ------------------------------------------------------------
// GET /api/v1/entreprises/{id}/tableau-de-bord/technicien
// ------------------------------------------------------------
void TableauDeBordController::technicien(const HttpRequestPtr &req,
                                         std::function<void(const HttpResponsePtr &)> &&callback,
                                         uint64_t entrepriseId)
{
    avecMembre(req, entrepriseId, ROLE_TECHNICIEN, callback, [=](const Membre &m)
               {
        auto db = app().getDbClient();
        auto erreurBd = [callback](const orm::DrogonDbException &e) { erreurServeur(callback, e); };
        auto corps = std::make_shared<Json::Value>();
        const uint64_t membreId = m.id;

        auto envoyer = [=]() { callback(HttpResponse::newHttpJsonResponse(*corps)); };

        // 3) Ses tickets actifs (affectés à lui, ou pour lesquels il a une intervention)
        auto etapeTickets = [=]() {
            db->execSqlAsync(
                SQL_TICKETS +
                    "WHERE t.entreprise_id = ? AND t.statut IN ('EN_COURS', 'EN_ATTENTE_CLIENT') "
                    "AND (t.membre_assigne_id = ? OR EXISTS (SELECT 1 FROM INTERVENTION i "
                    "     WHERE i.ticket_id = t.id AND i.technicien_id = ?)) " +
                    ORDRE_PRIORITE + "LIMIT 6",
                [=](const orm::Result &r) {
                    (*corps)["tickets"] = ticketsEnJson(r);
                    envoyer();
                },
                erreurBd, entrepriseId, membreId, membreId);
        };

        // 2) Interventions terminées sur 30 jours
        auto etapeTerminees = [=]() {
            db->execSqlAsync(
                "SELECT COUNT(*) AS n FROM INTERVENTION i JOIN TICKET t ON t.id = i.ticket_id "
                "WHERE t.entreprise_id = ? AND i.technicien_id = ? AND i.statut = 'TERMINEE' "
                "AND i.date_fin >= DATE_SUB(NOW(), INTERVAL 30 DAY)",
                [=](const orm::Result &r) {
                    (*corps)["indicateurs"]["terminees_30j"] = (Json::Int64)r[0]["n"].as<int64_t>();
                    etapeTickets();
                },
                erreurBd, entrepriseId, membreId);
        };

        // 1) Ses interventions ouvertes, classées par le serveur : retard, aujourd'hui, à venir, sans date
        db->execSqlAsync(
            "SELECT i.id, i.type, i.statut, i.date_debut, t.reference, t.titre, "
            "       c.nom AS client_nom, c.telephone AS client_telephone, al.nom_produit AS bien_nom, "
            "       (i.resultat IS NOT NULL AND i.resultat <> '') AS resultat_renseigne, "
            "       CASE WHEN i.date_debut IS NULL THEN 'sans_date' "
            "            WHEN DATE(i.date_debut) < CURDATE() THEN 'retard' "
            "            WHEN DATE(i.date_debut) = CURDATE() THEN 'aujourdhui' "
            "            ELSE 'a_venir' END AS groupe "
            "FROM INTERVENTION i "
            "JOIN TICKET t ON t.id = i.ticket_id "
            "JOIN UTILISATEUR c ON c.id = t.utilisateur_id "
            "LEFT JOIN BIEN_CLIENT b ON b.id = t.bien_client_id "
            "LEFT JOIN ACQUISITION_LIGNE al ON al.id = b.acquisition_ligne_id "
            "WHERE t.entreprise_id = ? AND i.technicien_id = ? AND i.statut IN ('PLANIFIEE', 'EN_COURS') "
            "AND (i.statut = 'EN_COURS' OR i.date_debut IS NULL OR i.date_debut < DATE_ADD(CURDATE(), INTERVAL 8 DAY)) "
            "ORDER BY (i.date_debut IS NULL), i.date_debut LIMIT 50",
            [=](const orm::Result &r) {
                Json::Value liste(Json::arrayValue);
                for (const auto &l : r)
                {
                    Json::Value e;
                    e["id"] = (Json::UInt64)l["id"].as<uint64_t>();
                    e["type"] = l["type"].as<std::string>();
                    e["statut"] = l["statut"].as<std::string>();
                    e["date_debut"] = texteOuNull(l, "date_debut");
                    e["groupe"] = l["groupe"].as<std::string>();
                    e["reference"] = l["reference"].as<std::string>();
                    e["titre"] = l["titre"].as<std::string>();
                    e["client_nom"] = l["client_nom"].as<std::string>();
                    e["client_telephone"] = texteOuNull(l, "client_telephone");
                    e["bien_nom"] = texteOuNull(l, "bien_nom");
                    e["resultat_renseigne"] = l["resultat_renseigne"].as<int>() != 0;
                    liste.append(e);
                }
                (*corps)["interventions"] = liste;
                etapeTerminees();
            },
            erreurBd, entrepriseId, membreId); });
}